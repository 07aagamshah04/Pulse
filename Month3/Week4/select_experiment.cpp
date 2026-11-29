/* =============================================================================
 * MONTH 3 / WEEK 4 — Experiment E: select() vs poll(), standalone
 * (Week 4 doc, Parts 1–3). NOT part of Pulse — the spec says: understand the
 * API, don't build a second server with it.
 *
 * Part 1 — the same question, asked both ways:
 *   3 connected sockets (fds A, B, C); only B has data waiting.
 *   select(): print the read bitmap BEFORE and AFTER, and the timeout
 *             before and after -> select() overwrites both.
 *   poll():   print events/revents before and after -> `events` survives.
 *   + the "writable" trap: ask select() about writability -> all 3 at once
 *     (Week 3's POLLOUT trap, in select() clothes).
 *
 * Part 2 — the 1,024 wall:
 *   move a socket to fd 1500 (dup2) — the kind of fd number Week 3's
 *   Experiment B reached (2004).
 *   poll() on fd 1500: works.
 *   FD_SET(1500, ...) in a child process: with _FORTIFY_SOURCE glibc kills
 *   it ("buffer overflow detected"); without, it silently writes PAST the
 *   fd_set into neighbouring memory — we show which byte got changed.
 *
 * Build both ways (in WSL):
 *   g++ -std=c++17 -O2 -Wall -Wextra                    select_experiment.cpp -o select_experiment
 *   g++ -std=c++17 -O2 -Wall -Wextra -U_FORTIFY_SOURCE  select_experiment.cpp -o select_experiment_nofortify
 * Run:  ./select_experiment          (needs ulimit -n > 1500; WSL has 10240)
 * ============================================================================= */
#include <arpa/inet.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <netinet/in.h>
#include <poll.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

static void die(const char *what)
{
    std::perror(what);
    _exit(1);
}

// Print bits 0..upto of an fd_set as "fd:bit" for the interesting fds.
static void print_set(const char *label, const fd_set &set, const int *fds, int n)
{
    std::printf("    %-22s", label);
    for (int i = 0; i < n; ++i)
    {
        std::printf("  fd %d=%d", fds[i], FD_ISSET(fds[i], &set) ? 1 : 0);
    }
    std::printf("\n");
}

int main()
{
    std::setvbuf(stdout, nullptr, _IOLBF, 0);

    // ---- a listening socket on 127.0.0.1:9090 and 3 connections to it ----
    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(9090);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(lfd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == -1) die("bind");
    if (listen(lfd, 8) == -1) die("listen");

    int client[3], server[3];
    for (int i = 0; i < 3; ++i)
    {
        client[i] = socket(AF_INET, SOCK_STREAM, 0);
        if (connect(client[i], reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == -1) die("connect");
        server[i] = accept(lfd, nullptr, nullptr);
        if (server[i] == -1) die("accept");
    }
    // Only client B sends something.
    if (write(client[1], "hi", 2) != 2) die("write");
    usleep(50 * 1000);

    std::printf("PART 1 — the same question, asked with select() and with poll()\n");
    std::printf("  server-side sockets: A = fd %d, B = fd %d, C = fd %d.  Only B has data waiting.\n\n",
                server[0], server[1], server[2]);

    // ------------------------------------------------------------ select()
    fd_set readfds;
    FD_ZERO(&readfds);
    int max_fd = 0;
    for (int fd : server)
    {
        FD_SET(fd, &readfds);
        if (fd > max_fd) max_fd = fd;
    }
    timeval tv{2, 0};
    std::printf("  select(max_fd + 1 = %d, &readfds, NULL, NULL, &timeout)\n", max_fd + 1);
    print_set("readfds BEFORE:", readfds, server, 3);
    std::printf("    %-22s  %ld s %ld us\n", "timeout BEFORE:", static_cast<long>(tv.tv_sec), static_cast<long>(tv.tv_usec));
    int r = select(max_fd + 1, &readfds, nullptr, nullptr, &tv);
    std::printf("    returned %d (number of ready fds)\n", r);
    print_set("readfds AFTER:", readfds, server, 3);
    std::printf("    %-22s  %ld s %ld us   <- overwritten too (Linux: time left)\n", "timeout AFTER:",
                static_cast<long>(tv.tv_sec), static_cast<long>(tv.tv_usec));
    std::printf("    -> A and C were ERASED from our set. To ask again, we must rebuild it from scratch.\n");
    std::printf("    sizeof(fd_set) = %zu bytes = %zu bits = FD_SETSIZE %d: fds 0..%d, no more\n\n",
                sizeof(fd_set), sizeof(fd_set) * 8, FD_SETSIZE, FD_SETSIZE - 1);

    // ------------------------------------------------------------ poll()
    pollfd pfds[3];
    for (int i = 0; i < 3; ++i) pfds[i] = pollfd{server[i], POLLIN, 0};
    std::printf("  poll(pfds, 3, 2000)      (sizeof(pollfd) = %zu bytes each)\n", sizeof(pollfd));
    for (int i = 0; i < 3; ++i)
        std::printf("    BEFORE  fd %d: events=POLLIN revents=%d\n", pfds[i].fd, pfds[i].revents);
    r = poll(pfds, 3, 2000);
    std::printf("    returned %d\n", r);
    for (int i = 0; i < 3; ++i)
        std::printf("    AFTER   fd %d: events=%s revents=%s\n", pfds[i].fd,
                    pfds[i].events == POLLIN ? "POLLIN" : "?", (pfds[i].revents & POLLIN) ? "POLLIN" : "0");
    std::printf("    -> events is untouched: the same array can be passed again as it is.\n\n");

    // ------------------------------------------------------ the writable trap
    fd_set writefds;
    FD_ZERO(&writefds);
    for (int fd : server) FD_SET(fd, &writefds);
    timeval zero{0, 0};
    r = select(max_fd + 1, nullptr, &writefds, nullptr, &zero);
    std::printf("  select() asking 'which are WRITABLE?' -> returned %d at once, nothing to write on any.\n", r);
    std::printf("    -> Week 3's POLLOUT trap, same in select(): only ask while there IS something to write.\n\n");

    // ================================================================ PART 2
    std::printf("PART 2 — the 1,024 wall (Week 3 Experiment B reached fd 2004)\n");
    int big = dup2(server[2], 1500); // the same socket C, now ALSO reachable as fd 1500
    if (big == -1) die("dup2 (is ulimit -n > 1500?)");
    if (write(client[2], "yo", 2) != 2) die("write");
    usleep(50 * 1000);

    pollfd p{big, POLLIN, 0};
    r = poll(&p, 1, 2000);
    std::printf("  poll() on fd %d: returned %d, revents=%s   -> no limit, works\n", big, r,
                (p.revents & POLLIN) ? "POLLIN" : "0");

#ifdef _FORTIFY_SOURCE
    std::printf("  this build: _FORTIFY_SOURCE=%d (glibc checks FD_SET's fd number)\n", _FORTIFY_SOURCE);
#else
    std::printf("  this build: no _FORTIFY_SOURCE (FD_SET does no checking at all)\n");
#endif
    std::printf("  FD_SET(%d, &set) in a child process...\n", big);

    pid_t child = fork();
    if (child == 0)
    {
        // An fd_set with 256 bytes of "neighbouring memory" right after it.
        struct
        {
            fd_set set;
            unsigned char neighbour[256];
        } g;
        std::memset(&g, 0, sizeof(g));
        volatile int fd = big; // runtime value: stop the compiler from seeing the constant
        FD_SET(fd, &g.set);
        /* volatile: really re-read memory. The out-of-bounds write is
           undefined behaviour, so the optimizer is allowed to assume
           `neighbour` is still all zeros and never look — itself a lesson. */
        volatile unsigned char *nb = g.neighbour;
        for (std::size_t i = 0; i < sizeof(g.neighbour); ++i)
        {
            if (nb[i] != 0)
            {
                std::printf("    child: no crash, but FD_SET wrote 0x%02x into neighbour[%zu] — memory\n"
                            "           that ISN'T the fd_set (bit %d - 1024 = %d -> byte %d). Silent corruption.\n",
                            nb[i], i, static_cast<int>(fd), static_cast<int>(fd) - 1024,
                            (static_cast<int>(fd) - 1024) / 8);
                _exit(0);
            }
        }
        std::printf("    child: nothing changed?\n");
        _exit(0);
    }
    int status = 0;
    waitpid(child, &status, 0);
    if (WIFSIGNALED(status))
    {
        std::printf("    child was KILLED by signal %d (%s): glibc refused fd %d >= FD_SETSIZE\n",
                    WTERMSIG(status), strsignal(WTERMSIG(status)), big);
    }

    for (int i = 0; i < 3; ++i)
    {
        close(client[i]);
        close(server[i]);
    }
    close(big);
    close(lfd);
    return 0;
}
