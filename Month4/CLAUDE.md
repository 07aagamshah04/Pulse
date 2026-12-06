# Pulse --- Month 4: `epoll`, Scalable Event Notification & Event-Loop Engineering

## Context: What Month 3 Taught

Month 3 changed Pulse from a thread-per-connection server into a
single-threaded, non-blocking event loop.

You learned to:

-   Set sockets to `O_NONBLOCK`.
-   Treat `EAGAIN` / `EWOULDBLOCK` as normal control flow rather than
    fatal errors.
-   Preserve incomplete input and unsent output in per-connection state.
-   Use a connection state machine to move through reading, parsing,
    routing, and writing.
-   Use `poll()` to wait until sockets are ready for I/O.
-   Keep the event loop responsive by ensuring handlers do not perform
    blocking work.

The Month 3 architecture is a major improvement over Month 2 for many
mostly-idle connections: it no longer creates one operating-system
thread per client.

However, `poll()` still requires the application to pass and scan a
collection of file descriptors on each wait. As the number of
connections grows, that repeated scanning can become a source of
overhead.

**Month 4 introduces Linux `epoll`**, the Linux I/O event notification
facility commonly used by high-concurrency network servers.

Keep the Month 3 implementation and benchmark results intact. Month 4
should be a measured architectural comparison, not a rewrite that
discards what you learned.

------------------------------------------------------------------------

## Month 4 Goal

Replace the `poll()`-based event notification layer with Linux `epoll`,
while keeping the rest of Pulse's non-blocking connection model as
stable as possible.

By the end of Month 4, Pulse should:

-   Use non-blocking sockets.
-   Manage connections through per-connection state.
-   Wait for readiness using `epoll`.
-   Register and modify interest in `EPOLLIN` and `EPOLLOUT` as
    connection state changes.
-   Handle disconnects, errors, partial reads, partial writes, and
    `EAGAIN` correctly.
-   Support a large number of mostly-idle connections without creating
    one thread per connection.
-   Have repeatable `poll()` vs `epoll` measurements, with client-side
    limitations documented.

**The objective is to understand why and when `epoll` helps---not merely
to replace one API call with another.**

### What Month 4 is not

Do not jump straight into edge-triggered mode, `io_uring`, multiple
event loops, or a worker pool. First make a correct, understandable
level-triggered `epoll` server.

------------------------------------------------------------------------

## Learning Goals

By the end of Month 4, you should be able to explain:

1.  What an I/O readiness notification means---and what it does not
    guarantee.
2.  How `epoll_create1()`, `epoll_ctl()`, and `epoll_wait()` work
    together.
3.  The difference between registering, modifying, and removing an fd.
4.  The difference between level-triggered and edge-triggered
    notification.
5.  Why `EPOLLOUT` should normally be enabled only when output is
    pending.
6.  Why non-blocking I/O is still necessary when using `epoll`.
7.  How to handle `EPOLLHUP`, `EPOLLERR`, and readable data arriving
    with a hang-up.
8.  Why `epoll` is generally a better fit than `poll()` for large sets
    of monitored descriptors on Linux.
9.  How to benchmark fairly without mistaking a load-generator
    bottleneck for a server bottleneck.

------------------------------------------------------------------------

# Week 1 --- Understand `epoll` Before Integrating It

**Goal:** Understand the API and its event model before changing Pulse's
server.

### Concepts to learn

-   Linux I/O multiplexing overview: `select()` → `poll()` → `epoll`.
-   `epoll` instance and its interest list / ready list at a conceptual
    level.
-   `epoll_create1(EPOLL_CLOEXEC)`.
-   `epoll_ctl()` operations:
    -   `EPOLL_CTL_ADD`
    -   `EPOLL_CTL_MOD`
    -   `EPOLL_CTL_DEL`
-   `epoll_wait()`.
-   `struct epoll_event` and its event mask.
-   `EPOLLIN`, `EPOLLOUT`, `EPOLLERR`, `EPOLLHUP`, and `EPOLLRDHUP`.
-   Level-triggered (LT) vs edge-triggered (ET) behavior.
-   Why readiness is not the same as "the entire request can be read" or
    "the entire response can be written."

### What to build

Create a small standalone experiment, separate from the main Pulse
server:

1.  Create an `epoll` instance.
2.  Create a pair of connected sockets (or use a listening socket and a
    client).
3.  Register one fd for `EPOLLIN`.
4.  Write data from the peer.
5.  Wait with `epoll_wait()` and inspect the returned events.
6.  Read the available data and observe what happens on the next wait.
7.  Repeat with a peer close and inspect hang-up-related events.

Keep this experiment small. The goal is to observe the API, not to build
a second server.

### Experiments

-   Register an fd, then try adding it again. Observe the error.
-   Modify an existing registration from `EPOLLIN` to
    `EPOLLIN | EPOLLOUT`.
-   Remove an fd with `EPOLL_CTL_DEL`.
-   Leave unread data in a socket under LT mode. Does it continue to be
    reported?
-   Read all available data. Does the fd stop appearing as readable?
-   Close the peer. Which event flags do you observe?
-   Compare the conceptual work performed by your `poll()` loop with the
    `epoll` registration model.

### Deliverables

-   `experiments/epoll_basics.cpp`.
-   A short `docs/epoll-notes.md` explaining the three main API calls
    and LT vs ET.
-   A small event log showing the results of the experiments.

### Estimated time

**6--8 hours**

------------------------------------------------------------------------

# Week 2 --- Replace `poll()` with Level-Triggered `epoll`

**Goal:** Integrate `epoll` into Pulse without changing the HTTP parser
or connection state machine unnecessarily.

### Concepts to learn

-   Creating and owning an epoll fd using RAII.
-   Registering the listening socket.
-   Registering accepted client sockets.
-   Mapping `poll()` interests to `epoll` interests.
-   Updating interest with `EPOLL_CTL_MOD`.
-   Removing closed connections with `EPOLL_CTL_DEL`.
-   Level-triggered behavior.
-   Choosing a sensible `maxevents` value for `epoll_wait()`.
-   Handling `EINTR` from `epoll_wait()`.

### What to build

Introduce a small abstraction such as `Epoll` or `EpollPoller`:

-   Own the epoll fd.
-   Provide focused operations to add, modify, and remove a socket.
-   Wrap `epoll_wait()` and return the events to the event loop.
-   Keep Linux-specific code isolated from the HTTP parser and router.

Then replace the Month 3 `poll()` wait mechanism with `epoll_wait()`.

Keep the event-loop responsibilities familiar:

1.  Wait for ready events.
2.  If the listening socket is readable, accept available connections.
3.  If a client is readable, attempt to read and advance its connection
    state.
4.  If a client is writable and has pending output, attempt to flush it.
5.  Remove and clean up connections that are finished or unrecoverable.

### Important implementation rules

-   **Keep client sockets non-blocking.** `epoll` does not make blocking
    reads or writes safe.
-   Start with **level-triggered mode**. Do not add `EPOLLET` yet.
-   Register `EPOLLOUT` only when a connection has bytes waiting to be
    sent. Most TCP sockets are writable most of the time; always
    watching for writable events can keep the loop busy.
-   When output is fully sent, remove `EPOLLOUT` from that connection's
    interest mask.
-   Treat `EAGAIN` / `EWOULDBLOCK` as "try again when readiness is
    reported."
-   Handle `EINTR` without treating it as a client failure.
-   When a hang-up is reported, do not automatically discard unread
    data. Process any readable bytes according to your connection policy
    before final cleanup.
-   Ensure each connection is removed from the epoll interest list and
    its fd is closed exactly once.

### Experiments

-   Run the same Month 3 HTTP tests against the epoll build.
-   Keep a client connected without sending a request. Confirm other
    clients still receive responses.
-   Send a request in fragments with delays between fragments.
-   Make a client stop reading while the server has output pending;
    observe partial writes and `EAGAIN` where reproducible.
-   Disconnect during request upload and during response delivery.
-   Confirm idle connections do not cause a busy loop.
-   Inspect the server's open descriptors with `ss` and
    `/proc/<pid>/fd`.

### Deliverables

-   Pulse server using level-triggered `epoll`.
-   `Epoll` / `EpollPoller` RAII wrapper.
-   Updated architecture notes.
-   Tests covering fragmented input, disconnects, idle connections, and
    pending output.

### Estimated time

**8--12 hours**

------------------------------------------------------------------------

# Week 3 --- Connection Lifecycle, Backpressure & Event Correctness

**Goal:** Make the epoll implementation reliable under awkward but
realistic socket behavior.

### Concepts to learn

-   Event masks and connection state transitions.
-   `EPOLLRDHUP` and peer half-close.
-   `EPOLLHUP` and `EPOLLERR`.
-   Backpressure: what happens when a client consumes data more slowly
    than the server produces it?
-   Why output buffers must be bounded.
-   Why event handling should not assume one event equals one complete
    operation.
-   Safe cleanup when multiple event flags are present.
-   Stale event and fd-lifecycle considerations.

### What to build

Review the connection state machine and make its transitions explicit.

For each connection, document:

-   Whether it is waiting for request bytes.
-   Whether a complete request has been parsed.
-   Whether a response is ready.
-   Whether response bytes remain to be written.
-   Whether the peer has closed its sending side.
-   Whether the connection is scheduled for cleanup.

Add or verify:

1.  A maximum request-buffer size.
2.  A maximum response/output-buffer size appropriate for this project.
3.  Correct partial-write handling.
4.  Correct interest-mask updates after every state transition.
5.  One cleanup path that removes the fd from epoll and closes it once.
6.  Useful logs for connection creation, state changes, errors, and
    closure.

Do not add keep-alive in this month. Continue using the existing
one-request-per-connection behavior.

### Experiments

**Slow reader**

-   Have a client connect and send a valid request.
-   Make the client read the response very slowly or temporarily stop
    reading.
-   Observe whether the server retains pending output.
-   Confirm the event loop continues serving other clients.
-   Verify that output buffering remains bounded.

**Many idle connections**

-   Open increasing numbers of connections and leave them idle.
-   Compare the epoll server with the Month 3 poll server.
-   Track connection count, fd count, memory, CPU, and response latency
    for a separate active client.
-   Do not assume the server is healthy just because it accepts all
    connections; verify that active requests remain responsive.

**Disconnect and cleanup**

-   Close clients before sending a request.
-   Close clients halfway through a request.
-   Close clients while a response is pending.
-   Repeatedly connect and disconnect clients.
-   Check that fd count and memory return close to baseline.

### Deliverables

-   Documented connection state transitions.
-   Bounded input and output buffers.
-   A test script or small client for slow-reader and disconnect cases.
-   Evidence that repeated connect/disconnect cycles do not leak fds.
-   A short note explaining the chosen half-close and cleanup policy.

### Estimated time

**8--10 hours**

------------------------------------------------------------------------

# Week 4 --- Benchmark `poll()` vs `epoll` and Understand the Trade-offs

**Goal:** Measure the two event-notification approaches under controlled
workloads and explain the results.

### Concepts to learn

-   Why `poll()` repeatedly scans the supplied descriptor array.
-   Why `epoll` maintains registrations and reports ready descriptors.
-   Why `epoll` is often advantageous when many descriptors are
    monitored but only a small fraction are active.
-   Why `epoll` is not automatically faster for every workload.
-   Throughput vs latency vs resource usage.
-   Load-generator saturation and benchmark validity.
-   The difference between connection count and active request rate.

### What to build

Create repeatable benchmark commands or scripts that run against both
implementations.

Keep the Month 3 poll implementation available through a Git branch or
tag. Use the same machine, compiler settings, request route, response
size, and test client wherever possible.

Benchmark at several connection levels, for example:

-   10 connections.
-   100 connections.
-   1,000 connections.
-   2,000 connections.
-   Higher counts only if the machine and test setup can handle them
    safely.

Use at least two workload shapes:

**A. Mostly idle connections**

-   Establish many connections.
-   Keep most of them open without sending requests.
-   Periodically send requests from a small active subset.
-   Measure active-client latency while idle connection count increases.

**B. Active short requests**

-   Send many small requests.
-   Compare throughput and latency at several concurrency levels.
-   Remember that your current one-request-per-connection design
    includes connection setup and teardown overhead.

Track:

-   Requests per second.
-   Average and tail latency (p95 / p99 if your tool supports them).
-   Server CPU usage.
-   Server memory.
-   Open fd count.
-   Number of active connections.
-   Client/load-generator CPU usage.

If `ab` saturates one client CPU core, record that limitation. Do not
interpret a client-limited result as the server's maximum capacity. A
multithreaded load generator such as `wrk` can be useful, but first
ensure the tool is installed and understand its own limits.

### Experiments

-   Compare poll and epoll with a small number of active connections.
-   Compare them with many mostly-idle connections.
-   Increase idle connection count while keeping active request rate
    roughly constant.
-   Compare CPU usage and latency, not only requests per second.
-   Repeat each benchmark in the same session and report variability.
-   Run a test where most sockets are ready, as well as one where only a
    small fraction are ready. Explain why the results may differ.

### Deliverables

-   `tools/bench_poll_vs_epoll.sh` or equivalent.
-   A results table containing the workload, connection count,
    throughput, latency, CPU, and memory.
-   A short `docs/month4-results.md` answering:
    -   Where did epoll help?
    -   Where was the difference small?
    -   Was the load generator a bottleneck?
    -   What did the measurements teach you about readiness
        notification?

### Estimated time

**6--8 hours**

------------------------------------------------------------------------

## Month 4 Architecture

``` text
                 Client A       Client B       Client C
                    |              |              |
                    +--------------+--------------+
                                   |
                             Linux TCP stack
                                   |
                    +--------------+--------------+
                    |                              |
             Listening socket                Client sockets
               O_NONBLOCK                      O_NONBLOCK
                    |                              |
                    +---------------+--------------+
                                    |
                             epoll instance
                                    |
                              epoll_wait()
                                    |
                         Single event-loop thread
                                    |
                 +------------------+------------------+
                 |                  |                  |
             Accept event       Read event         Write event
                 |                  |                  |
           accept clients      input buffer       output buffer
                                    |                  |
                              HTTP parser        partial write
                                    |                  |
                                 Router          EPOLLOUT interest
                                    |
                              HTTP response
                                    |
                           connection state
```

The event loop owns the connection lifecycle. Each client has state and
buffers, but does not need its own thread.

------------------------------------------------------------------------

## What Month 4 Leaves for Month 5

Month 4 gives Pulse a scalable Linux readiness-notification mechanism,
but it does not solve every server architecture problem.

  -----------------------------------------------------------------------
  Remaining problem       Why it matters          Possible next step
  ----------------------- ----------------------- -----------------------
  One event-loop thread   CPU-heavy work or       Move application work
                          blocking handlers delay to a bounded worker
                          every connection        pool

  Blocking application    A handler that sleeps   Separate I/O readiness
  tasks                   or waits on external    from application
                          work stalls the loop    execution

  Single event loop       One loop may become a   Explore multiple event
                          CPU or throughput       loops only after
                          bottleneck              measuring

  Level-triggered event   LT is simpler, but ET   Study edge-triggered
  handling                can reduce repeated     mode as a focused
                          notifications in some   experiment
                          designs                 

  No graceful shutdown    Detached or active work Add controlled shutdown
                          needs coordinated       and resource cleanup
                          lifecycle management    

  One request per         Connection setup costs  Consider HTTP
  connection              remain part of every    keep-alive as a
                          request                 separate protocol
                                                  milestone
  -----------------------------------------------------------------------

### Month 5 direction

The likely next step is a **bounded worker pool**:

-   Keep socket readiness and connection I/O in the event loop.
-   Send CPU-heavy or blocking application work to worker threads.
-   Return completed work to the event loop safely.
-   Bound the task queue and define overload behavior.
-   Measure whether the worker pool improves responsiveness without
    creating unbounded threads or memory use.

Do not implement this early just to make the architecture look
sophisticated. Month 5 should begin with a clear demonstration of which
work is blocking the event loop and why it belongs elsewhere.

------------------------------------------------------------------------

## Explicitly Out of Scope for Month 4

Do not add all of these at once:

-   `io_uring`.
-   Edge-triggered `epoll` as the default mode.
-   Multiple event-loop threads.
-   CPU affinity, NUMA, or lock-free queues.
-   DPDK or AF_XDP.
-   TLS or HTTP/2.
-   HTTP keep-alive.
-   A worker pool.
-   Database or distributed-system integrations.

These are possible future learning topics, not requirements for
completing Month 4.

------------------------------------------------------------------------

## Month 4 Completion Checklist

-   [ ] I can explain `epoll_create1`, `epoll_ctl`, and `epoll_wait`.
-   [ ] I can explain LT vs ET without confusing readiness with
    completed I/O.
-   [ ] The listening socket and client sockets are non-blocking.
-   [ ] Pulse uses level-triggered epoll correctly.
-   [ ] `EPOLLOUT` is enabled only while output is pending.
-   [ ] Partial reads and writes preserve connection state.
-   [ ] `EAGAIN`, `EINTR`, hang-ups, and socket errors are handled
    deliberately.
-   [ ] Repeated connect/disconnect tests do not leak descriptors.
-   [ ] Slow readers do not stall unrelated clients.
-   [ ] Many idle connections do not cause a busy loop.
-   [ ] Poll and epoll benchmarks use comparable conditions.
-   [ ] I can explain the measured results and the load generator's
    limitations.

## Project Progression

``` text
Month 1: Blocking I/O
         One thread handles one connection at a time

Month 2: Thread per connection
         Many clients progress concurrently, with one thread each

Month 3: Non-blocking I/O + poll
         One event loop manages many connection state machines

Month 4: Non-blocking I/O + epoll
         Linux event notification for a large set of connections

Month 5: Event loop + bounded worker pool
         Keep I/O responsive while offloading application work

Month 6: Performance engineering
         Profile, benchmark, identify bottlenecks, and document trade-offs
```

**Estimated Month 4 effort: approximately 28--38 focused hours.** Treat
this as a learning project alongside work---not a deadline. Correctness
and the ability to explain your measurements matter more than rushing to
the next API.
