#pragma once

#include "socket.hpp"
#include <cstddef>
#include <string>
#include <utility>

/* =============================================================================
 * MONTH 3 / WEEK 2 — Connection: the "order slip" for one client
 * -----------------------------------------------------------------------------
 * In Month 2, everything Pulse knew about a client lived in LOCAL variables of
 * handle_client(), on that client's own worker thread's stack (Week 2 doc,
 * Part 1). With ONE thread for every client (EventLoopServer), the thread
 * keeps walking away from each client, so that information has to live
 * somewhere that survives between visits: this struct.
 *
 * Each member replaces one Month 2 local (Week 2 doc, Part 2):
 *
 *   Month 2 (handle_client)          ->  Month 3 (Connection)
 *   Socket client                    ->  socket
 *   std::string raw_request          ->  input_buffer
 *   response.to_string()             ->  output_buffer
 *   `sent` inside write_all()        ->  bytes_written
 *   "which line the thread is on"    ->  state
 *
 * It's a plain struct on purpose: it only HOLDS the client's progress. The
 * code that moves a connection from one state to the next lives in
 * EventLoopServer (event_loop_server.cpp).
 * ============================================================================= */

/* MONTH 3 / WEEK 2 — the state machine's states (Week 2 doc, Part 3).
   Each one answers "what should the thread do NEXT time it visits?":
     Reading -> read() what's available, add it to input_buffer, ask the parser
     Writing -> write() as much of output_buffer as the socket will take
     Closed  -> nothing; the loop removes this connection (which closes the fd)
   The spec's REQUEST_COMPLETE / PROCESSING_REQUEST states are skipped: in
   Pulse, parsing + routing happen instantly inside one Reading visit, so no
   connection ever has to WAIT in them. */
enum class ConnState
{
    Reading,
    Writing,
    Closed
};

struct Connection
{
    /* C++ note: `explicit` + taking the Socket by value and moving it in —
       same ownership hand-over as handle_client(Socket client) in Month 1/2.
       After this, the Connection is the ONE owner of the fd; when the
       Connection is destroyed (erased from the server's map), ~Socket()
       closes it. Connection is therefore move-only too, like Socket. */
    explicit Connection(Socket s, std::string peer_name)
        : socket(std::move(s)), peer(std::move(peer_name)) {}

    Socket socket;               // owns the client's fd
    std::string peer;            // "127.0.0.1:54321" — only for log lines
    std::string input_buffer;    // every byte received so far (was raw_request)
    std::string output_buffer;   // the full response bytes, once we know them
    std::size_t bytes_written = 0; // how much of output_buffer has gone out (was write_all's `sent`)
    ConnState state = ConnState::Reading;

    /* MONTH 3 / WEEK 2 — two small flags, only so the log stays readable:
       peer_closed: read() returned 0 (the client shut its sending side).
                    See handle_read(): we may still owe it a response.
       write_stalled: we already logged "send buffer full" for this stall,
                    so the busy loop doesn't print it thousands of times. */
    bool peer_closed = false;
    bool write_stalled = false;
};
