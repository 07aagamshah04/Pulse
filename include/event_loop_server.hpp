#pragma once

#include "connection.hpp"
#include "router.hpp"
#include "server_stats.hpp"
#include "socket.hpp"
#include <cstdint>
#include <map>

/* =============================================================================
 * MONTH 3 / WEEK 2 — EventLoopServer: ONE thread, many connections
 * -----------------------------------------------------------------------------
 * The Month 3 alternative to TcpServer (which is kept, unchanged, as the
 * Month 2 thread-per-connection server). main.cpp picks one:
 *     ./pulse 8080         -> TcpServer       (Month 2)
 *     ./pulse 8080 busy    -> EventLoopServer, Week 2 busy loop
 *     ./pulse 8080 loop    -> EventLoopServer, Week 3 poll() event loop
 *
 * Every socket here is non-blocking (Week 1), and every client's progress is
 * kept in a Connection (connection.hpp), so the single thread never waits on
 * any one client.
 *
 * MONTH 3 / WEEK 3: two ways of deciding WHICH connection to visit WHEN —
 *   LoopMode::Busy (Week 2): visit everyone, non-stop. ~100% of one core
 *       even when idle (busy polling). Kept only so Week 3's experiments can
 *       compare against it.
 *   LoopMode::Poll (Week 3): poll() — sleep until the kernel says some
 *       sockets are ready, then visit only those. ~0% CPU when idle.
 *       Week 4: also stays at ~0% when out of fds (door_paused_).
 * Everything else (handle_read, handle_write, Connection) is shared by both:
 * only the "who, when" part of the loop differs (Week 3 doc, Part 6).
 * ============================================================================= */
enum class LoopMode
{
    Busy, // Week 2
    Poll  // Week 3
};

class EventLoopServer
{
public:
    /* Same socket()/setsockopt()/bind()/listen() as TcpServer's constructor,
       plus one extra step: the listening socket is made non-blocking, so
       accept() can never freeze the loop. Throws std::runtime_error on
       failure, like TcpServer. */
    EventLoopServer(uint16_t port, Router router, ServerStats &stats, LoopMode mode, int backlog = 128);

    void run(); // never returns — stop with Ctrl+C

private:
    void run_busy_loop();               // MONTH 3 / WEEK 2: visit everyone, non-stop
    void run_poll_loop();               // MONTH 3 / WEEK 3: poll(), then visit only the ready ones
    void remove_closed_connections();   // the cleanup pass both loops end each round with

    void accept_new_clients();          // accept() until EAGAIN: "nobody else is waiting"
    void handle_read(Connection &conn); // one visit to a Reading connection  (Week 2 doc, Part 4)
    void handle_write(Connection &conn);// one visit to a Writing connection  (Week 2 doc, Part 5)
    void start_response(Connection &conn, const HttpResponse &response); // Reading -> Writing
    void close_connection(Connection &conn, const char *reason);         // any -> Closed (log only; the loop erases it)

    Socket listen_socket_;
    uint16_t port_;
    Router router_;
    ServerStats &stats_;
    LoopMode mode_;

    /* MONTH 3 / WEEK 3: true while accept() keeps failing for a reason other
       than EAGAIN (typically EMFILE: "too many open files"). Used so the
       error is logged ONCE per streak. (The CPU side of that problem is
       door_paused_, below.) */
    bool accept_failing_ = false;

    /* MONTH 3 / WEEK 4 — the EMFILE fix (Week 4 doc, Part 5c). true while
       the listening socket ("the door") is LEFT OUT of poll()'s questions,
       because accept() can't succeed right now (no free fd). Without this,
       the waiting client keeps the door "ready", poll() returns at once,
       accept() fails again — a busy loop at 100% CPU. Cleared when a
       connection closes (an fd is free again) or after a 1 s poll() timeout
       (just try again). */
    bool door_paused_ = false;

    /* MONTH 3 / WEEK 2 — every open connection, keyed by its fd.
       C++ note: std::map<int, Connection> stores each Connection in its own
       heap node that never moves, and erase(it) returns the iterator to the
       next element — which is what makes "remove the Closed ones" safe in
       run(). A map keyed by fd also makes Week 3 easy: poll() reports
       readiness by fd, and run_poll_loop() looks the Connection up by that fd. */
    std::map<int, Connection> connections_;
};
