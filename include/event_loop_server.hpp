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
 *     ./pulse 8080 loop    -> EventLoopServer (Month 3)
 *
 * Every socket here is non-blocking (Week 1), and every client's progress is
 * kept in a Connection (connection.hpp), so the single thread never waits on
 * any one client.
 *
 * WEEK 2 ONLY: run() visits every connection over and over, whether anything
 * happened or not — busy polling, ~100% of one core even when idle (Week 1,
 * Experiment B; Week 2 doc, Part 6). Week 3 replaces "visit everyone
 * constantly" with poll(). The read/write code below stays the same.
 * ============================================================================= */
class EventLoopServer
{
public:
    /* Same socket()/setsockopt()/bind()/listen() as TcpServer's constructor,
       plus one extra step: the listening socket is made non-blocking, so
       accept() can never freeze the loop. Throws std::runtime_error on
       failure, like TcpServer. */
    EventLoopServer(uint16_t port, Router router, ServerStats &stats, int backlog = 128);

    void run(); // never returns — stop with Ctrl+C

private:
    void accept_new_clients();          // accept() until EAGAIN: "nobody else is waiting"
    void handle_read(Connection &conn); // one visit to a Reading connection  (Week 2 doc, Part 4)
    void handle_write(Connection &conn);// one visit to a Writing connection  (Week 2 doc, Part 5)
    void start_response(Connection &conn, const HttpResponse &response); // Reading -> Writing
    void close_connection(Connection &conn, const char *reason);         // any -> Closed (log only; the loop erases it)

    Socket listen_socket_;
    uint16_t port_;
    Router router_;
    ServerStats &stats_;

    /* MONTH 3 / WEEK 2 — every open connection, keyed by its fd.
       C++ note: std::map<int, Connection> stores each Connection in its own
       heap node that never moves, and erase(it) returns the iterator to the
       next element — which is what makes "remove the Closed ones" safe in
       run(). A map keyed by fd also makes Week 3 easy: poll() reports
       readiness by fd, and we'll look the Connection up by that fd. */
    std::map<int, Connection> connections_;
};
