/* =============================================================================
 * MONTH 4 / WEEK 1 — epoll_basics.cpp
 *
 * A small standalone program (NOT part of Pulse) to watch exactly what epoll
 * reports. Each experiment makes a fresh pair of connected TCP sockets on
 * 127.0.0.1 — "client" (plays the browser) and "server" (plays one of Pulse's
 * accepted client sockets) — and prints every epoll_wait() result.
 *
 *   build:  g++ -std=c++17 -O2 -Wall -o epoll_basics epoll_basics.cpp
 *   run:    ./epoll_basics A      (or B C D E F G H, or "all")
 *
 *   A  ADD twice, MOD/DEL something never added        -> the errors
 *   B  first event: client sends "hello"                -> what comes back
 *   C  level-triggered: leave data unread               -> reported again?
 *   D  EPOLLOUT with nothing to send                    -> how often reported?
 *   E  edge-triggered: same as C with EPOLLET           -> reported again?
 *   F  the client closes (3 ways)                       -> which flags?
 *   G  DEL, close() without DEL, and the dup() trap     -> still reported?
 *   H  poll() vs epoll_wait() cost with N idle sockets  -> Month 3's problem
 * ============================================================================= */
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/epoll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace
{
    void die(const char *what)
    {
        std::perror(what);
        std::exit(1);
    }

    void set_nonblocking(int fd)
    {
        int flags = fcntl(fd, F_GETFL, 0);
        if (flags == -1 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) == -1)
            die("fcntl");
    }

    /* "EPOLLIN|EPOLLRDHUP" instead of a number. */
    std::string flags(uint32_t ev)
    {
        std::string s;
        auto add = [&](uint32_t bit, const char *name) {
            if (ev & bit) { if (!s.empty()) s += '|'; s += name; }
        };
        add(EPOLLIN, "EPOLLIN");
        add(EPOLLOUT, "EPOLLOUT");
        add(EPOLLRDHUP, "EPOLLRDHUP");
        add(EPOLLHUP, "EPOLLHUP");
        add(EPOLLERR, "EPOLLERR");
        return s.empty() ? "(none)" : s;
    }

    /* Bytes sitting unread in fd's receive buffer. */
    int unread(int fd)
    {
        int n = 0;
        ioctl(fd, FIONREAD, &n);
        return n;
    }

    /* A connected TCP pair over loopback: client <-> server. */
    struct Pair
    {
        int client = -1;
        int server = -1;
    };

    Pair make_pair()
    {
        int lst = socket(AF_INET, SOCK_STREAM, 0);
        if (lst == -1) die("socket");
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0; // let the kernel pick a free port
        if (bind(lst, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == -1) die("bind");
        if (listen(lst, 1) == -1) die("listen");
        socklen_t len = sizeof(addr);
        getsockname(lst, reinterpret_cast<sockaddr *>(&addr), &len);

        Pair p;
        p.client = socket(AF_INET, SOCK_STREAM, 0);
        if (connect(p.client, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == -1) die("connect");
        p.server = accept(lst, nullptr, nullptr);
        if (p.server == -1) die("accept");
        close(lst);
        set_nonblocking(p.server); // like Pulse's accept_new_clients()
        return p;
    }

    /* One epoll_wait() and print what came back. Returns n. */
    int wait_and_show(int epfd, int timeout_ms, const char *label)
    {
        epoll_event events[8];
        int n = epoll_wait(epfd, events, 8, timeout_ms);
        std::printf("  epoll_wait(%s, timeout %d ms) -> n = %d", label, timeout_ms, n);
        for (int i = 0; i < n; ++i)
            std::printf("   [data.fd=%d  %s]", events[i].data.fd, flags(events[i].events).c_str());
        std::printf("\n");
        return n;
    }

    void ctl(int epfd, int op, int fd, uint32_t ev, const char *what)
    {
        epoll_event e{};
        e.events = ev;
        e.data.fd = fd;
        int r = epoll_ctl(epfd, op, fd, (op == EPOLL_CTL_DEL) ? nullptr : &e);
        if (r == 0)
            std::printf("  %-48s -> 0 (ok)\n", what);
        else
            std::printf("  %-48s -> -1, errno = %s (%s)\n", what,
                        errno == EEXIST ? "EEXIST" : errno == ENOENT ? "ENOENT" : errno == EBADF ? "EBADF" : "?",
                        std::strerror(errno));
    }

    /* read() until EAGAIN or 0; print a summary. */
    void drain(int fd, const char *who)
    {
        char buf[4096];
        long total = 0;
        for (;;)
        {
            ssize_t n = read(fd, buf, sizeof(buf));
            if (n > 0) { total += n; continue; }
            if (n == 0) { std::printf("  read(%s): %ld bytes, then read() = 0 (peer closed)\n", who, total); return; }
            if (errno == EAGAIN || errno == EWOULDBLOCK) { std::printf("  read(%s): %ld bytes, then EAGAIN (nothing more right now)\n", who, total); return; }
            std::printf("  read(%s): %ld bytes, then -1 errno = %s\n", who, total, std::strerror(errno));
            return;
        }
    }

    void title(const char *t) { std::printf("\n================ %s\n", t); }

    /* ------------------------------------------------------------------ */
    void exp_A()
    {
        title("A - ADD twice / MOD and DEL something never added");
        Pair p = make_pair();
        int epfd = epoll_create1(EPOLL_CLOEXEC);
        std::printf("  epoll_create1(EPOLL_CLOEXEC) -> epfd = %d (just another fd)\n", epfd);
        ctl(epfd, EPOLL_CTL_ADD, p.server, EPOLLIN, "ADD server fd (first time)");
        ctl(epfd, EPOLL_CTL_ADD, p.server, EPOLLIN, "ADD server fd (AGAIN)");
        ctl(epfd, EPOLL_CTL_MOD, p.client, EPOLLIN, "MOD client fd (never added)");
        ctl(epfd, EPOLL_CTL_DEL, p.client, 0, "DEL client fd (never added)");
        ctl(epfd, EPOLL_CTL_MOD, p.server, EPOLLIN | EPOLLOUT, "MOD server fd -> EPOLLIN|EPOLLOUT");
        ctl(epfd, EPOLL_CTL_DEL, p.server, 0, "DEL server fd");
        ctl(epfd, EPOLL_CTL_DEL, p.server, 0, "DEL server fd (AGAIN)");
        close(p.client); close(p.server); close(epfd);
    }

    void exp_B()
    {
        title("B - first event: client sends \"hello\"");
        Pair p = make_pair();
        int epfd = epoll_create1(EPOLL_CLOEXEC);
        ctl(epfd, EPOLL_CTL_ADD, p.server, EPOLLIN, "ADD server fd, EPOLLIN");
        std::printf("  -- nothing sent yet:\n");
        wait_and_show(epfd, 0, "nothing sent");
        write(p.client, "hello", 5);
        std::printf("  -- client wrote \"hello\" (5 bytes):\n");
        wait_and_show(epfd, 1000, "after hello");
        std::printf("  unread bytes on server: %d\n", unread(p.server));
        drain(p.server, "server");
        wait_and_show(epfd, 0, "after reading all");
        close(p.client); close(p.server); close(epfd);
    }

    void lt_or_et(bool et)
    {
        Pair p = make_pair();
        int epfd = epoll_create1(EPOLL_CLOEXEC);
        uint32_t ev = EPOLLIN | (et ? EPOLLET : 0);
        ctl(epfd, EPOLL_CTL_ADD, p.server, ev, et ? "ADD server fd, EPOLLIN|EPOLLET" : "ADD server fd, EPOLLIN (level-triggered)");
        char big[2000];
        std::memset(big, 'x', sizeof(big));
        write(p.client, big, sizeof(big));
        std::printf("  -- client wrote 2000 bytes:\n");
        wait_and_show(epfd, 1000, "1st");
        char buf[100];
        ssize_t n = read(p.server, buf, sizeof(buf));
        std::printf("  read only %zd bytes -> %d still unread\n", n, unread(p.server));
        wait_and_show(epfd, 0, "2nd, data left");
        wait_and_show(epfd, 0, "3rd, data left");
        wait_and_show(epfd, 0, "4th, data left");
        if (et)
        {
            write(p.client, "more", 4);
            std::printf("  -- client wrote 4 MORE bytes (a new 'edge'):\n");
            wait_and_show(epfd, 1000, "after new data");
            wait_and_show(epfd, 0, "again");
        }
        drain(p.server, "server");
        wait_and_show(epfd, 0, "after reading all");
        close(p.client); close(p.server); close(epfd);
    }

    void exp_C() { title("C - level-triggered: leave data unread"); lt_or_et(false); }
    void exp_E() { title("E - edge-triggered (EPOLLET): leave data unread"); lt_or_et(true); }

    void exp_D()
    {
        title("D - EPOLLOUT with nothing to send");
        Pair p = make_pair();
        int epfd = epoll_create1(EPOLL_CLOEXEC);
        ctl(epfd, EPOLL_CTL_ADD, p.server, EPOLLIN, "ADD server fd, EPOLLIN");
        wait_and_show(epfd, 0, "EPOLLIN only");
        ctl(epfd, EPOLL_CTL_MOD, p.server, EPOLLIN | EPOLLOUT, "MOD -> EPOLLIN|EPOLLOUT (nothing to send!)");
        int hits = 0;
        for (int i = 1; i <= 5; ++i)
        {
            char lbl[32];
            std::snprintf(lbl, sizeof(lbl), "call %d", i);
            hits += wait_and_show(epfd, 0, lbl);
        }
        std::printf("  -> reported %d out of 5 times, with nothing to write\n", hits);
        /* How fast would a loop spin? Count wake-ups in 1 second. */
        auto t0 = std::chrono::steady_clock::now();
        long wakes = 0;
        epoll_event e[8];
        while (std::chrono::steady_clock::now() - t0 < std::chrono::seconds(1))
            wakes += epoll_wait(epfd, e, 8, -1); // -1 = "sleep until something is ready"
        std::printf("  a loop that waits with timeout -1 (forever) woke up %ld times in 1 second\n", wakes);
        ctl(epfd, EPOLL_CTL_MOD, p.server, EPOLLIN, "MOD back -> EPOLLIN");
        wait_and_show(epfd, 0, "after MOD back");
        close(p.client); close(p.server); close(epfd);
    }

    void exp_F()
    {
        for (int with_rdhup = 1; with_rdhup >= 0; --with_rdhup)
        {
            uint32_t ev = EPOLLIN | (with_rdhup ? EPOLLRDHUP : 0);
            const char *asked = with_rdhup ? "asked for EPOLLIN|EPOLLRDHUP" : "asked for EPOLLIN only";

            std::printf("\n================ F1 - client closes, nothing sent (%s)\n", asked);
            {
                Pair p = make_pair();
                int epfd = epoll_create1(EPOLL_CLOEXEC);
                ctl(epfd, EPOLL_CTL_ADD, p.server, ev, "ADD server fd");
                close(p.client);
                wait_and_show(epfd, 1000, "after close");
                drain(p.server, "server");
                close(p.server); close(epfd);
            }

            std::printf("\n================ F2 - client sends a request, THEN closes (%s)\n", asked);
            {
                Pair p = make_pair();
                int epfd = epoll_create1(EPOLL_CLOEXEC);
                ctl(epfd, EPOLL_CTL_ADD, p.server, ev, "ADD server fd");
                const char *req = "GET /hello HTTP/1.1\r\nHost: x\r\n\r\n";
                write(p.client, req, std::strlen(req));
                close(p.client);
                wait_and_show(epfd, 1000, "after request+close");
                std::printf("  unread bytes on server: %d (the request is still there?)\n", unread(p.server));
                drain(p.server, "server");
                close(p.server); close(epfd);
            }

            std::printf("\n================ F3 - server sent data, client closes WITHOUT reading it -> reset (%s)\n", asked);
            {
                Pair p = make_pair();
                int epfd = epoll_create1(EPOLL_CLOEXEC);
                ctl(epfd, EPOLL_CTL_ADD, p.server, ev, "ADD server fd");
                write(p.server, "response nobody reads", 21);
                usleep(50 * 1000);  // let the bytes land in the client's receive buffer
                close(p.client);    // unread data -> the kernel sends RST, not FIN
                wait_and_show(epfd, 1000, "after reset");
                drain(p.server, "server");
                close(p.server); close(epfd);
            }
        }
    }

    void exp_G()
    {
        title("G1 - DEL, then the client sends");
        {
            Pair p = make_pair();
            int epfd = epoll_create1(EPOLL_CLOEXEC);
            ctl(epfd, EPOLL_CTL_ADD, p.server, EPOLLIN, "ADD server fd");
            ctl(epfd, EPOLL_CTL_DEL, p.server, 0, "DEL server fd");
            write(p.client, "hello", 5);
            wait_and_show(epfd, 200, "after DEL + hello");
            close(p.client); close(p.server); close(epfd);
        }
        title("G2 - close() WITHOUT DEL, then the client sends");
        {
            Pair p = make_pair();
            int epfd = epoll_create1(EPOLL_CLOEXEC);
            ctl(epfd, EPOLL_CTL_ADD, p.server, EPOLLIN, "ADD server fd");
            close(p.server);
            std::printf("  close(server fd) — no DEL\n");
            write(p.client, "hello", 5);
            wait_and_show(epfd, 200, "after close + hello");
            ctl(epfd, EPOLL_CTL_DEL, p.server, 0, "DEL the closed fd now");
            close(p.client); close(epfd);
        }
        title("G3 - the dup() trap: close() the registered fd, but a copy is still open");
        {
            Pair p = make_pair();
            int epfd = epoll_create1(EPOLL_CLOEXEC);
            ctl(epfd, EPOLL_CTL_ADD, p.server, EPOLLIN, "ADD server fd");
            int copy = dup(p.server);
            std::printf("  dup(server fd %d) -> fd %d ; close(fd %d) — no DEL\n", p.server, copy, p.server);
            int old = p.server;
            close(p.server);
            write(p.client, "hello", 5);
            wait_and_show(epfd, 200, "after close + hello");
            std::printf("  ^ reported for data.fd=%d, a number we already closed\n", old);
            ctl(epfd, EPOLL_CTL_DEL, old, 0, "DEL that old fd number");
            close(copy); close(p.client); close(epfd);
        }
    }

    /* H: Month 3's problem in miniature. N idle socketpairs + 1 active one.
       Time one wait call when exactly ONE socket is ready.
       (Unix-domain socketpairs for the idle ones: they're cheap to make and
       poll() checks them the same way it checks TCP sockets.) */
    void exp_H()
    {
        title("H - cost of ONE wait call with N idle sockets and 1 ready");
        std::printf("  %8s  %18s  %18s\n", "idle", "poll() us/call", "epoll_wait us/call");
        for (int idle : {0, 100, 1000, 2000, 4000})
        {
            std::vector<int> keep; // both ends, to close later
            std::vector<int> watched;
            for (int i = 0; i < idle; ++i)
            {
                int sv[2];
                if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == -1) die("socketpair");
                keep.push_back(sv[0]); keep.push_back(sv[1]);
                watched.push_back(sv[0]);
            }
            int act[2];
            socketpair(AF_UNIX, SOCK_STREAM, 0, act);
            write(act[1], "x", 1);       // never read -> stays ready (level-triggered)
            watched.push_back(act[0]);

            // poll(): build the list once (Pulse rebuilt it every round — even more work)
            std::vector<pollfd> fds;
            for (int fd : watched) fds.push_back(pollfd{fd, POLLIN, 0});
            const int rounds = 2000;
            auto t0 = std::chrono::steady_clock::now();
            for (int r = 0; r < rounds; ++r)
                poll(fds.data(), fds.size(), -1);
            auto t1 = std::chrono::steady_clock::now();

            // epoll: register each once
            int epfd = epoll_create1(EPOLL_CLOEXEC);
            for (int fd : watched)
            {
                epoll_event e{};
                e.events = EPOLLIN;
                e.data.fd = fd;
                epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &e);
            }
            epoll_event out[64];
            auto t2 = std::chrono::steady_clock::now();
            for (int r = 0; r < rounds; ++r)
                epoll_wait(epfd, out, 64, -1);
            auto t3 = std::chrono::steady_clock::now();

            double us_poll = std::chrono::duration<double, std::micro>(t1 - t0).count() / rounds;
            double us_ep = std::chrono::duration<double, std::micro>(t3 - t2).count() / rounds;
            std::printf("  %8d  %18.2f  %18.2f\n", idle, us_poll, us_ep);

            close(epfd);
            for (int fd : keep) close(fd);
            close(act[0]); close(act[1]);
        }
    }
} // namespace

int main(int argc, char **argv)
{
    std::string which = (argc > 1) ? argv[1] : "all";
    setvbuf(stdout, nullptr, _IOLBF, 0);
    auto want = [&](const char *x) { return which == "all" || which == x; };
    if (want("A")) exp_A();
    if (want("B")) exp_B();
    if (want("C")) exp_C();
    if (want("D")) exp_D();
    if (want("E")) exp_E();
    if (want("F")) exp_F();
    if (want("G")) exp_G();
    if (want("H")) exp_H();
    return 0;
}
