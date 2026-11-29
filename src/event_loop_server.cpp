#include "event_loop_server.hpp"

#include "http_parser.hpp"
#include "logger.hpp"
#include <arpa/inet.h>  // htons, ntohs, inet_ntop
#include <cerrno>       // errno, EAGAIN, EWOULDBLOCK, EINTR
#include <cstring>      // strerror
#include <fcntl.h>      // fcntl, F_GETFL, F_SETFL, O_NONBLOCK — Week 1
#include <netinet/in.h> // sockaddr_in
#include <poll.h>       // MONTH 3 / WEEK 3: poll(), struct pollfd, POLLIN / POLLOUT / POLLERR / POLLHUP / POLLNVAL
#include <sstream>
#include <stdexcept>
#include <sys/socket.h> // socket, bind, listen, accept, setsockopt
#include <unistd.h>     // read, write
#include <utility>
#include <vector>

namespace
{
    [[noreturn]] void throw_errno(const char *what)
    {
        throw std::runtime_error(std::string(what) + ": " + std::strerror(errno));
    }

    /* MONTH 3 / WEEK 1, now used for real: read the flags, add O_NONBLOCK,
       write them all back (Week 1 doc, Part 2 — "why read the flags first"). */
    void set_nonblocking(int fd)
    {
        int flags = ::fcntl(fd, F_GETFL);
        if (flags == -1 || ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) == -1)
        {
            throw_errno("fcntl(O_NONBLOCK)");
        }
    }

    /* MONTH 3 / WEEK 1, Experiment C as a function: is this -1 just "not
       now" (keep the connection) or a real error (close it)? */
    bool would_block(int err) { return err == EAGAIN || err == EWOULDBLOCK; }

    // Same 1 MiB cap as tcp_server.cpp's kMaxRequestSize (Month 1 / Week 3).
    constexpr std::size_t kMaxRequestSize = 1024 * 1024;

    std::string fd_tag(const Connection &conn)
    {
        return "[fd " + std::to_string(conn.socket.fd()) + "] ";
    }
}

EventLoopServer::EventLoopServer(uint16_t port, Router router, ServerStats &stats, LoopMode mode, int backlog)
    : port_(port), router_(std::move(router)), stats_(stats), mode_(mode)
{
    /* Month 1 / Week 1 — the same four steps as TcpServer's constructor (see
       tcp_server.cpp for each one explained line by line). Duplicated here
       rather than shared so the Month 2 TcpServer stays exactly as it was. */
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd == -1)
    {
        throw_errno("socket");
    }
    listen_socket_ = Socket(fd);

    int opt = 1;
    if (::setsockopt(listen_socket_.fd(), SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) == -1)
    {
        throw_errno("setsockopt");
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(port_);
    if (::bind(listen_socket_.fd(), reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == -1)
    {
        throw_errno("bind");
    }
    if (::listen(listen_socket_.fd(), backlog) == -1)
    {
        throw_errno("listen");
    }

    /* MONTH 3 / WEEK 2 — the one NEW step: a non-blocking listening socket
       (Week 2 doc, Part 6). Otherwise accept() in run() would wait for a
       new client, and every existing client would freeze meanwhile —
       Month 1's problem, moved from read() to accept(). Now accept() says
       -1 / EAGAIN when nobody is waiting, and the loop carries on. */
    set_nonblocking(listen_socket_.fd());

    std::ostringstream line;
    line << "Pulse listening on port " << port_ << "... (MONTH 3 "
         << (mode_ == LoopMode::Poll ? "WEEK 3/4 poll() event loop" : "WEEK 2 busy loop")
         << ": ONE thread, non-blocking sockets, stats mode: " << ServerStats::mode_name() << ")";
    log_line(line.str());
}

void EventLoopServer::run()
{
    if (mode_ == LoopMode::Poll)
    {
        run_poll_loop();
    }
    else
    {
        run_busy_loop();
    }
}

/* =============================================================================
 * MONTH 3 / WEEK 3 — the event loop (Week 3 doc, Parts 3–6)
 *
 *   loop forever:
 *       build the list: the door -> POLLIN (nothing while paused, Week 4),
 *                       each Connection -> POLLIN or POLLOUT (by state)
 *       poll(list)            <- the ONLY place this thread ever waits
 *       the door is ready     -> accept until EAGAIN
 *       a client is ready     -> handle_read / handle_write (Week 2, unchanged)
 *       remove every connection that is now Closed
 *
 * Compared with run_busy_loop() below, only the "who to visit, and when" part
 * changed. A silent client now costs nothing: it sits in the list, poll()
 * never reports it, and nobody calls read() on it.
 * ============================================================================= */
void EventLoopServer::run_poll_loop()
{
    std::vector<pollfd> fds;

    for (;;)
    {
        /* ---------------------------------------------------------------
         * 1. Build the list (Week 3 doc, Part 4). Rebuilt every round,
         *    because connections come and go and change state, and the
         *    state decides what we ask about each one.
         *    C++ note: clear() keeps the vector's memory, so after the
         *    first few rounds this allocates nothing.
         * --------------------------------------------------------------- */
        fds.clear();
        /* fds[0]: the door — "tell me when someone is waiting".
           MONTH 3 / WEEK 4: while the door is paused (EMFILE, doc Part 5c),
           ask about it for NOTHING (events = 0). It stays at fds[0] so the
           rest of the loop doesn't change, but poll() can't wake us for it:
           the same rule as POLLOUT — never ask about something that's
           "ready" but that we can't act on. */
        fds.push_back(pollfd{listen_socket_.fd(), static_cast<short>(door_paused_ ? 0 : POLLIN), 0});

        for (const auto &entry : connections_)
        {
            const Connection &conn = entry.second;
            /* THE POLLOUT RULE (Week 3 doc, Part 4): ask for POLLOUT only
               while there's something to write. A connected socket is almost
               always writable, so asking all the time would make poll()
               return immediately, forever — busy looping again. The state
               machine gives us the rule for free: Writing -> POLLOUT,
               Reading -> POLLIN. (Closed ones were removed last round.) */
            short events = (conn.state == ConnState::Writing) ? POLLOUT : POLLIN;
            fds.push_back(pollfd{conn.socket.fd(), events, 0});
        }

        /* ---------------------------------------------------------------
         * 2. Sleep until at least one of them is ready.
         *    timeout -1 = "as long as it takes": an idle Pulse uses ~0% CPU
         *    here, state S — the kernel wakes it when packets arrive.
         *    C++ note: nfds_t is poll()'s own unsigned type for the count.
         * --------------------------------------------------------------- */
        /* MONTH 3 / WEEK 4: while the door is paused, wake up after at most
           1 s anyway and try accept() again — in case no connection closes
           to free an fd. (1 wake-up per second instead of ~millions.) */
        int timeout_ms = door_paused_ ? 1000 : -1;
        int ready = ::poll(fds.data(), static_cast<nfds_t>(fds.size()), timeout_ms);
        if (ready == 0)
        {
            door_paused_ = false; // the 1 s timeout: re-open the door and try once more
            continue;
        }
        if (ready == -1)
        {
            if (errno == EINTR)
            {
                continue; // Week 1, Experiment C: a signal woke us early — nothing is wrong, poll again
            }
            std::ostringstream err;
            err << "poll: " << std::strerror(errno);
            log_error(err.str());
            continue;
        }

        /* ---------------------------------------------------------------
         * 3. Visit ONLY what poll() reported (revents != 0).
         *    Readiness, not completion (Week 3 doc, Part 5): POLLIN may be
         *    8 bytes of "GET /hel", POLLOUT may be room for 47 KB of a
         *    16 MB response. handle_read/handle_write already cope with
         *    that — read/write until EAGAIN, keep the rest in the Connection.
         * --------------------------------------------------------------- */
        if (fds[0].revents & POLLIN)
        {
            accept_new_clients(); // several may be waiting: it loops until EAGAIN
        }

        for (std::size_t i = 1; i < fds.size(); ++i)
        {
            short revents = fds[i].revents;
            if (revents == 0)
            {
                continue; // not ready: no read(), no EAGAIN, no CPU — the whole point of poll()
            }

            /* Look the Connection up by fd. Always found: nothing erases from
               connections_ until step 4, and accept_new_clients() above only
               ADDS entries (with fds that weren't in this round's list). */
            auto it = connections_.find(fds[i].fd);
            if (it == connections_.end())
            {
                continue;
            }
            Connection &conn = it->second;

            if (revents & POLLNVAL)
            {
                // "That fd isn't open" — can only be a bug in our bookkeeping. Say so loudly.
                log_error(fd_tag(conn) + "poll: POLLNVAL (fd not open) — bug in connection bookkeeping");
                close_connection(conn, "POLLNVAL");
                continue;
            }

            /* POLLHUP / POLLERR are always reported, asked for or not. We
               don't handle them separately: the next read()/write() returns
               0 or the real error, and handle_read/handle_write already know
               what to do with those (Week 1, Experiment C rules). */
            bool was_reading = (conn.state == ConnState::Reading);
            if (was_reading && (revents & (POLLIN | POLLHUP | POLLERR)))
            {
                handle_read(conn);
            }
            /* Two ways to get here in Writing:
                 - it was already Writing and poll() said POLLOUT: the send
                   buffer has room again (Week 2, Experiment D's stall);
                 - it was Reading a moment ago and handle_read() just built
                   the response. Try sending straight away: a small response
                   fits, so it's all sent without another round of poll(). */
            bool writable_now = (revents & (POLLOUT | POLLHUP | POLLERR)) != 0;
            if (conn.state == ConnState::Writing && (was_reading || writable_now))
            {
                handle_write(conn);
            }
        }

        // 4. Cleanup — same separate pass as Week 2.
        remove_closed_connections();
    }
}

/* =============================================================================
 * MONTH 3 / WEEK 2 — the busy loop (Week 2 doc, Part 6), kept for comparison
 * (`./pulse 8080 busy`).
 *
 *   loop forever:
 *       accept every new client that is waiting
 *       for each connection:  Reading -> handle_read,  Writing -> handle_write
 *       remove every connection that is now Closed
 *
 * Nothing in here ever waits: every syscall is on a non-blocking fd, so each
 * one returns immediately. That's also the catch — when nothing is
 * happening, this loop still spins at full speed: ~100% of one core (busy
 * polling, Week 1 Experiment B). run_poll_loop() above fixes exactly that.
 * ============================================================================= */
void EventLoopServer::run_busy_loop()
{
    for (;;)
    {
        accept_new_clients();

        for (auto &entry : connections_)
        {
            Connection &conn = entry.second;
            if (conn.state == ConnState::Reading)
            {
                handle_read(conn);
            }
            /* Not `else if`: when handle_read() has just built a response
               (Reading -> Writing), try sending it in this same visit —
               for a small response like /hello, the whole thing goes out
               right away. */
            if (conn.state == ConnState::Writing)
            {
                handle_write(conn);
            }
        }

        remove_closed_connections();
    }
}

/* MONTH 3 / WEEK 2 — cleanup (Week 2 doc, Part 7). Shared by both loops.
   Removing while iterating is the classic container bug, so it's a separate
   pass, using the erase-returns-next-iterator pattern: `it = erase(it)` never
   touches the erased element again. Erasing destroys the Connection -> its
   Socket -> ~Socket() calls close(). No fd can leak, however the connection
   ended. */
void EventLoopServer::remove_closed_connections()
{
    for (auto it = connections_.begin(); it != connections_.end();)
    {
        if (it->second.state == ConnState::Closed)
        {
            stats_.on_connection_closed();
            it = connections_.erase(it); // the Socket's destructor closes the fd here
            /* MONTH 3 / WEEK 4: an fd just became free — if the door was
               paused because of EMFILE, start asking about it again. */
            if (door_paused_)
            {
                door_paused_ = false;
                log_line("an fd was freed -> watching the door again");
            }
        }
        else
        {
            ++it;
        }
    }
}

void EventLoopServer::accept_new_clients()
{
    /* Several clients may have connected since the last pass, so accept()
       until the kernel says "nobody else is waiting" (EAGAIN). */
    for (;;)
    {
        sockaddr_in client_addr{};
        socklen_t addr_len = sizeof(client_addr);
        int client_fd = ::accept(listen_socket_.fd(), reinterpret_cast<sockaddr *>(&client_addr), &addr_len);
        if (client_fd == -1)
        {
            if (would_block(errno))
            {
                return; // the normal case almost every time round the loop
            }
            if (errno == EINTR)
            {
                continue;
            }
            /* MONTH 3 / WEEK 3–4 — e.g. EMFILE, "too many open files": the
               process has hit its fd limit (`ulimit -n`). The client stays
               queued at the door, so the door stays "ready". Week 3 kept
               asking poll() about it anyway -> poll() returned at once, every
               round: 100% CPU (Week 4, Experiment D2). Now we PAUSE THE DOOR:
               run_poll_loop() stops asking about it until a connection closes
               or 1 s passes (Week 4 doc, Part 5c). Logged once per streak so
               the log isn't flooded. */
            if (!accept_failing_)
            {
                std::ostringstream err;
                err << "accept: " << std::strerror(errno)
                    << " -> pausing the door until an fd is free (logged once until accept() works again)";
                log_error(err.str());
                accept_failing_ = true;
            }
            door_paused_ = true;
            return;
        }
        accept_failing_ = false;

        Socket client(client_fd); // RAII from the first moment, as in Month 1/2

        /* MONTH 3 / WEEK 2 — a socket fresh out of accept() is BLOCKING, even
           though the listening socket isn't (Linux doesn't copy the flag —
           Week 1 doc, Part 2). One forgotten set_nonblocking() here and the
           first read() on a silent client would freeze the whole server. */
        try
        {
            set_nonblocking(client.fd());
        }
        catch (const std::exception &e)
        {
            log_error(e.what());
            continue; // `client` closes the fd as it goes out of scope
        }

        /* C++ note: inet_ntop() writes into OUR buffer (thread-safe), unlike
           inet_ntoa()'s shared static buffer in tcp_server.cpp. With one
           thread either is fine; this is just the better habit. */
        char ip[INET_ADDRSTRLEN] = {};
        ::inet_ntop(AF_INET, &client_addr.sin_addr, ip, sizeof(ip));
        std::string peer = std::string(ip) + ":" + std::to_string(ntohs(client_addr.sin_port));

        int fd = client.fd();
        /* C++ note: emplace builds the Connection directly inside the map,
           moving the Socket in. After this line `client` is empty (fd -1),
           and the map's Connection is the one owner. */
        connections_.emplace(fd, Connection(std::move(client), peer));
        stats_.on_connection_opened();

        std::ostringstream line;
        line << "[fd " << fd << "] Client connected: " << peer << " -> state Reading ("
             << connections_.size() << " open connection(s), still 1 thread)";
        log_line(line.str());
    }
}

/* =============================================================================
 * MONTH 3 / WEEK 2 — one visit to a Reading connection (Week 2 doc, Part 4)
 *
 * Month 2's handle_client() loop did: parse -> read() (and WAIT) -> append ->
 * parse ... until Complete. Here, read() never waits, so one visit does:
 *   1. read() everything that's available right now (until EAGAIN),
 *      appending to conn.input_buffer
 *   2. ask the same, unchanged HttpParser::parse() about ALL bytes so far
 *   3. Complete / Malformed -> build the response, go to Writing
 *      Incomplete            -> stay in Reading; the bytes are safe in the
 *                               Connection until the next visit
 * ============================================================================= */
void EventLoopServer::handle_read(Connection &conn)
{
    char chunk[4096];
    bool got_bytes = false;

    for (;;)
    {
        ssize_t n = ::read(conn.socket.fd(), chunk, sizeof(chunk));

        if (n > 0)
        {
            conn.input_buffer.append(chunk, static_cast<std::size_t>(n));
            got_bytes = true;

            std::ostringstream line;
            line << fd_tag(conn) << "read " << n << " bytes -> input_buffer now " << conn.input_buffer.size() << " bytes";
            log_line(line.str());

            if (conn.input_buffer.size() > kMaxRequestSize)
            {
                break; // stop reading; the size check below answers 400
            }
            continue; // there may be more bytes waiting — keep reading until EAGAIN
        }

        if (n == 0)
        {
            /* The client shut its sending side. It may still be waiting for
               our answer — e.g. `printf 'GET / ...' | nc -N` sends the whole
               request AND the close in one go, and both can show up in this
               same visit. So don't close yet: first see (below) whether what
               we already have is a complete request. */
            conn.peer_closed = true;
            break;
        }

        // n == -1: Week 1, Experiment C — look at errno before deciding anything.
        if (would_block(errno))
        {
            break; // EAGAIN: nothing more right now. NOT an error — keep the connection.
        }
        if (errno == EINTR)
        {
            continue; // interrupted by a signal: just try again
        }
        std::ostringstream err;
        err << fd_tag(conn) << "read: " << std::strerror(errno);
        log_error(err.str());
        close_connection(conn, "read error");
        return;
    }

    if (!got_bytes && !conn.peer_closed)
    {
        return; // nothing new since the last visit (a silent client) — the busy loop's ~100% CPU, spent right here
    }

    if (conn.input_buffer.size() > kMaxRequestSize)
    {
        std::ostringstream line;
        line << fd_tag(conn) << "Request exceeded " << kMaxRequestSize << " bytes without completing — responding 400 Bad Request.";
        log_line(line.str());
        start_response(conn, HttpResponse::bad_request());
        return;
    }

    ParseResult result = HttpParser::parse(conn.input_buffer); // Month 1 / Week 3's parser, UNCHANGED

    if (result.status == ParseStatus::Complete)
    {
        std::ostringstream line;
        line << fd_tag(conn) << "parser: Complete (" << conn.input_buffer.size() << " bytes): "
             << result.request.method << " " << result.request.path << " " << result.request.version;
        log_line(line.str());

        /* Same 500 handling as Month 2 / Week 3. NOTE: the handler runs ON
           THE ONE AND ONLY THREAD. A handler that sleeps (GET /slow)
           freezes every client for that long — non-blocking sockets don't
           help, because the waiting is in our code, not in a syscall
           (Week 2 doc, Part 6, "The /slow trap"). */
        HttpResponse response = HttpResponse::internal_server_error();
        try
        {
            response = router_.route(result.request);
        }
        catch (const std::exception &e)
        {
            std::ostringstream err;
            err << fd_tag(conn) << "handler threw: " << e.what() << " — responding 500 Internal Server Error";
            log_error(err.str());
        }
        start_response(conn, response);
        return;
    }

    if (result.status == ParseStatus::Malformed)
    {
        std::ostringstream line;
        line << fd_tag(conn) << "parser: Malformed (" << conn.input_buffer.size() << " bytes) — responding 400 Bad Request.";
        log_line(line.str());
        start_response(conn, HttpResponse::bad_request());
        return;
    }

    // ParseStatus::Incomplete
    if (conn.peer_closed)
    {
        close_connection(conn, "client closed before completing a request");
        return;
    }
    std::ostringstream line;
    line << fd_tag(conn) << "parser: Incomplete -> stay in Reading (the " << conn.input_buffer.size()
         << " bytes wait in input_buffer while the thread serves others)";
    log_line(line.str());
}

/* Reading -> Writing: the response is decided, so turn it into bytes once and
   keep them in the Connection. Counted here, like Month 2 counted just before
   write_all() (ServerStats::on_response). */
void EventLoopServer::start_response(Connection &conn, const HttpResponse &response)
{
    stats_.on_response(response.status_code());
    conn.output_buffer = response.to_string();
    conn.bytes_written = 0;
    conn.state = ConnState::Writing;

    std::ostringstream line;
    line << fd_tag(conn) << "-> state Writing (" << response.status_code() << ", "
         << conn.output_buffer.size() << " bytes to send)";
    log_line(line.str());
}

/* =============================================================================
 * MONTH 3 / WEEK 2 — one visit to a Writing connection (Week 2 doc, Part 5)
 *
 * Month 2's write_all() looped until every byte was out, WAITING whenever the
 * kernel's send buffer was full, with `sent` (a local) remembering progress.
 * Here: write what fits right now, remember the rest in conn.bytes_written,
 * and on EAGAIN (send buffer full) leave and come back on a later visit.
 * ============================================================================= */
void EventLoopServer::handle_write(Connection &conn)
{
    while (conn.bytes_written < conn.output_buffer.size())
    {
        const char *data = conn.output_buffer.data() + conn.bytes_written;
        std::size_t remaining = conn.output_buffer.size() - conn.bytes_written;

        ssize_t n = ::write(conn.socket.fd(), data, remaining);

        if (n > 0)
        {
            conn.bytes_written += static_cast<std::size_t>(n);

            /* A partial write: the kernel took SOME of what we offered. Only
               logged for big responses, where it actually happens. */
            if (static_cast<std::size_t>(n) < remaining || conn.write_stalled)
            {
                std::ostringstream line;
                line << fd_tag(conn) << (conn.write_stalled ? "send buffer has room again: " : "partial write: ")
                     << "write() took " << n << " of " << remaining << " bytes offered -> bytes_written "
                     << conn.bytes_written << " / " << conn.output_buffer.size();
                log_line(line.str());
                conn.write_stalled = false;
            }
            continue;
        }

        if (n == -1 && would_block(errno))
        {
            /* The kernel's send buffer for this socket is full (the client
               isn't reading fast enough). Month 2 would wait right here.
               We leave, stay in Writing, and bytes_written says exactly where
               to resume. Logged once per stall, not on every busy-loop visit. */
            if (!conn.write_stalled)
            {
                std::ostringstream line;
                line << fd_tag(conn) << "write() -> EAGAIN: send buffer full. Stay in Writing, serve others, resume later ("
                     << conn.output_buffer.size() - conn.bytes_written << " bytes still to send)";
                log_line(line.str());
                conn.write_stalled = true;
            }
            return;
        }
        if (n == -1 && errno == EINTR)
        {
            continue;
        }

        // A real error — e.g. EPIPE / ECONNRESET: the client went away (SIGPIPE is ignored in main.cpp).
        std::ostringstream err;
        err << fd_tag(conn) << "write: " << std::strerror(errno);
        log_error(err.str());
        close_connection(conn, "write error");
        return;
    }

    close_connection(conn, "response fully sent");
}

void EventLoopServer::close_connection(Connection &conn, const char *reason)
{
    conn.state = ConnState::Closed; // run() erases it after this pass

    std::ostringstream line;
    line << fd_tag(conn) << "-> state Closed (" << reason << ")";
    log_line(line.str());
}
