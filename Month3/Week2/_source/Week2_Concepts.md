---
title: "Pulse — Month 3, Week 2: Concepts"
subtitle: "One thread, many half-finished clients: the Connection object and its state machine"
---

<style>
details { background:#fafafa; border:1px solid #ddd; border-radius:6px; padding:0.3em 1.2em 1em; margin:1.2em 0; }
details[open] { padding-bottom:1.2em; }
summary { cursor:pointer; font-weight:600; padding:0.8em 0; color:#444; }
.big { background:#fff8e1; border:2px solid #f0c040; border-radius:8px; padding:1em 1.4em; margin:1.4em 0; font-size:1.05em; }
</style>

# The whole week in one paragraph

**The goal of Month 3:** one thread serves all clients. **Week 1** gave us the first piece: with `O_NONBLOCK`, `read()` never gets stuck, so the thread can leave a client that hasn't sent anything and go to the next one. But that raises a new question: **when the thread leaves client A halfway through a request, how does it remember where A was?** In Month 2 it never had to, because each client had its own thread and that thread simply stayed inside `handle_client()` until the end. Everything about the client (the bytes received so far, the response, where the code was up to) lived on that thread's stack. This week we **move all of that out of the stack and into an object, the `Connection`**. One `Connection` per client, each with its own input buffer, output buffer, and a **state** saying what should happen next. That's the most important design change of Month 3.

**How to read this doc:** the main text explains each idea in plain words, through Pulse's own code. Grey **"▶ … (optional)"** boxes hold extra detail.

| Part | The Pulse question it answers |
|---|---|
| 0 | Why do we want one thread at all? (reminder) |
| 1 | Where does Month 2 Pulse keep "how far this client has got"? |
| 2 | What is a `Connection` object, and what goes in it? |
| 3 | What is a state machine, and what are a Pulse connection's states? |
| 4 | How do we read a request that arrives in pieces? (input buffer) |
| 5 | How do we send a response that doesn't go out in one go? (output buffer) |
| 6 | How does one thread go round all the connections this week, before `poll()`? |
| 7 | When is a connection finished, and how do we clean it up? |
| 8 | Month 2 vs Month 3 so far |
| 9 | The experiments this week |
| 10 | Concept check |

---

# Part 0 — Why one thread? (a reminder)

### Why not keep one thread per client (Month 2)?

Month 2 **works**: a silent client doesn't block anyone else. The problem is **cost**. Here's what Month 2, Week 4 measured:

- **Every open connection = 1 thread, about 49 KB of memory.**
- **2,000 idle clients = 2,000 threads, about 98 MB.** And all 2,000 threads were doing **nothing**, just sleeping in `read()` and waiting.
- **Creating a thread takes about as long as answering `/hello`.** So for a quick request, Pulse spent as much effort *creating the worker* as *doing the work*.
- **More clients = more threads, with no limit.** Pulse kept going until it hit a system limit (the open-file limit came first).

Real servers have thousands of connected clients, and **most of them are idle at any moment**: they're reading the page, typing, or on a slow network. Giving each one a thread that just sleeps is a waste.

### The restaurant picture

<div class="analogy">
<b>Month 2:</b> a new waiter for every customer who walks in. Most waiters just stand next to their table doing nothing while the customer reads the menu. 2,000 customers = 2,000 waiters standing around.<br><br>
<b>Month 3:</b> <b>one waiter</b> walks between all the tables and only helps a table <b>when it needs something</b>. Customers who are just reading the menu cost nothing.
</div>

### So why did Week 1 come first?

One waiter only works if they **never get stuck at one table**. A blocking `read()` is getting stuck: "I'll stand here until this customer orders." That's Month 1, where one silent client froze everyone.

Week 1's `O_NONBLOCK` fixed that: `read()` says "nothing yet" straight away, so the waiter can move on.

### And Week 2

If the waiter keeps walking away from tables, they need to **write down** each table's order, because they can't keep 50 orders in their head. That's the `Connection` object: the order slip on each table. The rest of this doc is about that slip.

<div class="big">
<b>In one line:</b> Month 2 = lots of threads, mostly sleeping, each costing memory. Month 3 = one thread that <b>never gets stuck</b> (Week 1) and <b>writes down each client's progress</b> (Week 2).
</div>

---

# Part 1 — Where Month 2 keeps a client's progress

Here's Month 2's `handle_client()` in [src/tcp_server.cpp](../../src/tcp_server.cpp), cut down to the parts that matter:

```cpp
void TcpServer::handle_client(Socket client) const
{
    std::string raw_request;        // (1) bytes received so far
    char chunk[4096];
    HttpResponse response = ...;    // (2) the response, once we know it

    for (;;)
    {
        ParseResult result = HttpParser::parse(raw_request);
        if (result.status == ParseStatus::Complete) { response = router_.route(...); break; }
        if (result.status == ParseStatus::Malformed) { break; }
        ssize_t n = ::read(client.fd(), chunk, sizeof(chunk));    // (3) "I'm waiting for more bytes"
        ...
        raw_request.append(chunk, n);
    }

    write_all(client.fd(), ...);    // (4) "I'm sending the response"
}
```

Everything Pulse knows about this client is in **local variables on the worker thread's stack**:

| What Pulse needs to remember | Where Month 2 keeps it |
|---|---|
| which socket | `client` (a local `Socket`) |
| the bytes received so far | `raw_request` (a local `std::string`) |
| the response to send | `response` (a local `HttpResponse`) |
| how much of the response has been sent | `sent`, a local inside `write_all()` |
| **what step it's on**: still reading? already writing? | **nowhere written down.** It's simply *which line of code the thread is on*: inside the `for` loop = reading, inside `write_all()` = writing |

That last row is the sneaky one. In Month 2, nobody ever writes down "this client is in the reading step". The thread just **is** at that line of code, so the step is remembered automatically.

This works because the thread **never leaves** `handle_client()` until the client is done. If the client is slow, the thread waits, and its stack (with `raw_request` on it) stays alive the whole time.

### Why that breaks with one thread

Now picture Month 3's single thread with three clients, the example from the spec:

```
Client A:  sent  "GET /hello HTTP/1.1\r\nHost: x\r\n\r\n"   (complete)
Client B:  connected, sent nothing
Client C:  sent  "GET /hel"                                  (half a request)
```

The thread can't wait inside C's `read()` (Week 1). It has to **leave** C, go and help A, check B, then come back to C later. But when a function returns, **its stack frame is thrown away**, and with it `raw_request = "GET /hel"`. When the thread comes back to C, it would have forgotten C ever sent anything.

<div class="big">
<b>The problem in one line:</b> in Month 2 the <b>thread's stack</b> remembered each client. In Month 3 one thread serves everyone, so the memory of each client has to live somewhere that <b>survives</b> when the thread walks away.
</div>

<div class="analogy">
<b>Analogy (the restaurant from Month 2, Week 4):</b> Month 2 hired <b>one waiter per table</b>. Each waiter remembers their own table's order in their head, because they never leave it. Month 3 has <b>one waiter for the whole restaurant</b>. They can't keep 50 orders in their head while walking between tables, so they use an <b>order slip on each table</b>: what's been ordered so far, what's been served, and what happens next. The waiter walks up, reads the slip, does the next step, updates the slip, and moves on.
</div>

The order slip is the `Connection` object.

---

# Part 2 — The `Connection` object

Take every row of the table in Part 1 and turn it into a **member of an object** instead of a local variable:

| Month 2: local variable | Month 3: `Connection` member | What it holds |
|---|---|---|
| `client` | `socket` | the `Socket` (still the same RAII class; it closes the fd when the `Connection` is destroyed) |
| `raw_request` | `input_buffer` | every byte received so far, e.g. `"GET /hel"` |
| `response.to_string()` | `output_buffer` | the full response bytes, once we know them |
| `sent` inside `write_all()` | `bytes_written` | how many bytes of `output_buffer` have actually gone out |
| *"which line the thread is on"* | `state` | **what should happen next**: reading, writing, or finished |

As a sketch (the real design gets decided when we build it):

```cpp
enum class ConnState { Reading, Writing, Closed };

struct Connection
{
    Socket      socket;           // owns the fd
    std::string input_buffer;     // bytes received so far
    std::string output_buffer;    // response bytes to send
    size_t      bytes_written = 0;
    ConnState   state = ConnState::Reading;
};
```

And the server keeps **one `Connection` per connected client** in a container, for example a `std::vector<Connection>` or a `std::map<int, Connection>` keyed by fd.

The key change in thinking: the **code** no longer holds the progress, the **data** does. Any `Connection` can be picked up at any moment, by the same one thread, and continued from exactly where it stopped, because everything needed is written inside it.

### What does *not* change

- **`HttpParser::parse()`:** unchanged. It already takes "all bytes so far" and answers `Complete` / `Incomplete` / `Malformed` (Month 1, Week 3). That's exactly what Week 2 needs. It just gets called with `conn.input_buffer` instead of `raw_request`.
- **`Router` and the handlers:** unchanged.
- **`HttpResponse::to_string()`:** unchanged. Its result goes into `conn.output_buffer`.
- **`Socket`:** unchanged. A `Connection` *owns* one, so when a `Connection` is removed from the container, the fd closes automatically (RAII, Month 1).

Only the **loop around them** changes: the "keep reading until done" loop in `handle_client()` gets cut into small steps that can stop and resume.

---

# Part 3 — The state machine

A **state machine** sounds fancy. It's just two things:

1. a **small list of states** a thing can be in, and
2. **rules for moving between them**: "when X happens in state A, go to state B".

A traffic light is one: states red / green / yellow, and rules like "after 30 s in green, go to yellow". A Pulse connection is one too:

```
              bytes arrive, parser says Incomplete
                     ┌──────────┐
                     │          │
                     ▼          │
  accept() ──►  ┌─────────┐ ────┘
                │ READING │
                └─────────┘
                     │
                     │ parser says Complete  → route it, build the response
                     │ parser says Malformed → build a 400
                     │ (output_buffer is now full of response bytes)
                     ▼
                ┌─────────┐ ────┐
                │ WRITING │     │ write() sent some, but not all → stay, try later
                └─────────┘ ◄───┘
                     │
                     │ bytes_written == output_buffer.size()   (all sent)
                     ▼
                ┌─────────┐
                │ CLOSED  │ ──► remove from the container (Socket closes the fd)
                └─────────┘

  From READING or WRITING, straight to CLOSED if:
    read() returns 0 (client left) · a real error (not EAGAIN / EINTR) · request too big → after sending 400
```

Each state answers **"what should the thread do next time it visits this connection?"**:

| State | What the thread does when it visits | Matches Month 2's… |
|---|---|---|
| `Reading` | `read()` whatever is available, add it to `input_buffer`, ask the parser | the `for (;;)` loop with `read()` |
| `Writing` | `write()` as much of `output_buffer` as the socket will take | `write_all()` |
| `Closed` | nothing: remove the connection | the end of `handle_client()`, when `client` is destroyed |

**Why does the spec list five states** (`READING_REQUEST`, `REQUEST_COMPLETE`, `PROCESSING_REQUEST`, `WRITING_RESPONSE`, `CLOSED`) and this doc three? Because in Pulse, "request complete" and "processing" both happen **instantly, in the same visit**: the moment the parser says `Complete`, we call the router and get the response in microseconds. Nothing ever needs to *wait* in those states, so we can go straight from `Reading` to `Writing`. A state is only worth having if a connection can **sit in it** between visits. (If handlers were slow, "processing" would become a real state. That's Month 5's worker pool.)

<div class="analogy">
<b>Analogy:</b> the order slip on each table has a status line: <i>ordering</i> → <i>food on the way</i> → <i>done</i>. The waiter doesn't need to remember anything. They read the status and do what it says.
</div>

---

# Part 4 — The input buffer: requests that arrive in pieces

You've seen requests arrive in pieces twice already. Month 1, Week 3, and again in Week 1's first test run:

```
[  3.000 s] read() returned 8 after waiting 3.000 s: "GET /hel"
[  4.201 s] read() returned 4 after waiting 1.200 s: "lo\r\n"
```

The rule hasn't changed: **one `read()` is not one request.** What changes is what happens *between* the pieces.

- **Month 2:** the thread waits inside `read()` for the next piece. `raw_request` stays alive on its stack.
- **Month 3:** the thread **leaves**. `"GET /hel"` stays safe in `conn.input_buffer`. When the thread visits again and `"lo HTTP/1.1\r\n..."` has arrived, it's appended to the same buffer, and the parser now says `Complete`.

### One visit to a connection in `Reading`

In plain steps:

1. `read()` from the socket.
2. Look at what came back. This is **Week 1, Experiment C, turned into code**:
   - `n > 0`: append the bytes to `input_buffer`, then go back to step 1. There may be more bytes waiting, so keep reading until you get `EAGAIN`.
   - `n == 0`: the client left. Go to `Closed`.
   - `-1` with `EAGAIN`: nothing more right now. **Stop reading, keep the connection**, and move on to the next client.
   - `-1` with `EINTR`: just try `read()` again.
   - `-1` with anything else: a real error. Go to `Closed`.
3. Ask `HttpParser::parse(input_buffer)`:
   - `Complete`: route it, put `response.to_string()` into `output_buffer`, go to `Writing`.
   - `Malformed`: put a 400 into `output_buffer`, go to `Writing`.
   - `Incomplete`: stay in `Reading`. Nothing is lost; the bytes are in the buffer.
4. The size limit from Month 1 (`kMaxRequestSize`, 1 MiB) still applies to `input_buffer`. Too big = 400.

Notice the big difference from Month 2: `EAGAIN` used to be impossible (blocking socket), and Pulse closed the client on any `-1`. Now `EAGAIN` is **the normal way a visit ends**.

---

# Part 5 — The output buffer: responses that don't go out in one go

### What `write()` really does

When Pulse calls `write(fd, data, 1000)`, the bytes don't fly straight to the client. They're copied into the **kernel's send buffer** for that socket, a waiting area the kernel then sends over the network at its own pace. `write()` returns **how many bytes it managed to copy in**.

- If there's plenty of room in the send buffer: all 1000 go in, and `write()` returns 1000.
- If there's only room for 300: `write()` returns **300**. The other 700 haven't been sent. That's a **partial write**.
- If the buffer is completely full: a blocking socket **waits** for room. A non-blocking socket returns `-1` with **`EAGAIN`**, exactly like `read()` in Week 1.

### Month 2 already handled this, by waiting

Pulse's `write_all()` has always looped:

```cpp
while (sent < len)
{
    ssize_t n = ::write(fd, data + sent, len - sent);
    ...
    sent += n;
}
```

With a blocking socket, a full send buffer just means `write()` waits inside the loop, and `sent` (a local) remembers the progress. Same pattern as reading: **the thread waits, and the stack remembers.**

### Month 3: write what fits, remember the rest

One thread can't wait for one client's send buffer to drain. So:

1. `write(fd, output_buffer.data() + bytes_written, output_buffer.size() - bytes_written)`
2. `n > 0`: `bytes_written += n`. If everything has been sent, go to `Closed`. If not, try again.
3. `-1` with `EAGAIN`: the send buffer is full. **Stop, stay in `Writing`, move on**, and come back later. `bytes_written` remembers exactly where to resume.
4. `-1` with `EINTR`: try again. Any other error: `Closed`.

`bytes_written` is just `write_all()`'s `sent` variable, moved off the stack into the `Connection`. Same idea as `input_buffer` replacing `raw_request`.

### Will we actually see a partial write?

**Not with normal Pulse responses.** `/hello` sends about 100 bytes, and on your machine the send buffer starts at 16 KB and can grow up to 4 MB (`/proc/sys/net/ipv4/tcp_wmem`). A 100-byte response always fits. Partial writes only happen when:

- the response is **big** (hundreds of KB or more), **and**
- the client **reads slowly or not at all**, so the send buffer fills up and stays full.

That's why Experiment D sets up exactly that situation on purpose: a large response, and a client that doesn't read. The spec warns about this too: *don't expect partial writes to happen unless you force them.*

<div class="analogy">
<b>Analogy:</b> the kernel's send buffer is a mailbox slot of limited size. You push a stack of letters through. If the slot is full, you can't push any more right now. Month 2 stood there until there was room. Month 3 writes "posted 300 of 1000" on the order slip and goes to serve another table.
</div>

---

# Part 6 — Going round all the connections (this week only)

`poll()` is Week 3. So this week, how does the one thread decide **which connection to visit**? The simplest possible way: **visit all of them, over and over.**

```
loop forever:
    try accept()        // listening socket is non-blocking too: EAGAIN = nobody new, carry on
    for each connection:
        if Reading:  do one Reading visit   (Part 4)
        if Writing:  do one Writing visit   (Part 5)
    remove every connection that is now Closed
```

Two things to notice:

1. **The listening socket must be non-blocking too.** Otherwise `accept()` would wait for a new client, and every existing client would freeze. That's the Month 1 problem again, just in `accept()` instead of `read()`. With `O_NONBLOCK`, `accept()` returns `-1 / EAGAIN` when nobody new is waiting, and the loop carries on.
2. **This loop is busy polling.** It keeps calling `read()` and `accept()` on every socket even when nothing is happening. That's exactly Week 1, Experiment B: **100% of a core**. We accept that **for this week only**, because the point of Week 2 is the `Connection` and its states, not efficiency. Week 3 swaps "visit everybody, constantly" for "`poll()`: sleep until the kernel says which sockets are ready". The `Connection` code stays the same; only *who decides when to visit* changes.

<div class="analogy">
<b>Analogy:</b> this week the waiter walks round every table non-stop, checking each slip, even when nobody needs anything. Exhausting, but every table gets served. Week 3 gives each table a bell.
</div>

### The `/slow` trap

`GET /slow` sleeps for 5 seconds inside its handler. In Month 2, that only froze its own worker thread. With one thread for everybody, **that `sleep()` freezes every client for 5 seconds**, because the one thread is busy sleeping instead of visiting connections.

Non-blocking sockets don't help here at all: the waiting isn't in `read()` or `write()`, it's in our own code. Keep this in mind for the experiments. It's a preview of Week 3, Experiment D, and of why Month 5 adds a worker pool.

---

# Part 7 — When is a connection finished?

A connection goes to `Closed` in exactly these cases:

| Case | Why |
|---|---|
| all of `output_buffer` has been written | the response is delivered. Pulse uses `Connection: close`, one request per connection, so it's done |
| `read()` returned `0` | the client left before finishing its request |
| a real error from `read()` / `write()` (not `EAGAIN`, not `EINTR`) | the connection is broken (e.g. `ECONNRESET`) |

Malformed and too-large requests *don't* close straight away: they go to `Writing` first, so the client gets its 400.

**Cleanup is one line:** remove the `Connection` from the container. Its `Socket` member is destroyed with it, and `~Socket()` calls `close()`. That's the same RAII guarantee as Month 1 and Month 2, so no fd can leak, however the connection ends.

**One C++ trap to watch:** removing items from a container *while looping over it* (e.g. `erase` inside a `for` over a `std::vector`) is a classic bug. The usual safe pattern is "mark them `Closed` during the loop, remove them all afterwards". That's why Part 6's loop removes closed connections as a separate step.

---

# Part 8 — Month 2 vs Month 3 so far

| | Month 2 | Month 3, Week 2 |
|---|---|---|
| Threads | 1 per client | **1 for everyone** |
| Where a client's progress lives | the worker thread's stack | a **`Connection` object** |
| "What step is this client on?" | which line of code its thread is on | the `state` member |
| A silent client | its own thread sleeps in `read()` | its `Connection` sits in `Reading`. Each visit gets `EAGAIN`, and the thread moves on |
| Half a request | stays in `raw_request` while the thread waits | stays in `input_buffer` while the thread serves others |
| Response doesn't fit | `write_all()` waits | `bytes_written` remembers, `Writing` resumes later |
| CPU while everyone is idle | ~0% (all threads asleep) | **~100% this week** (busy loop). Fixed by `poll()` in Week 3 |
| Parser, router, handlers | — | **unchanged** |

---

# Part 9 — The experiments this week

The full commands, predictions and results will go in **notes.html**, as in Week 1.

| Experiment | What we'll do | The Pulse question |
|---|---|---|
| **A — Silent client** | open a connection that sends nothing, then `curl /hello` | Does the second client still get its response with one thread? (Month 1: no. Month 2: yes, using 2 threads. Month 3: ?) |
| **B — Fragmented request** | send `GET /hel`, wait, send the rest | Does `input_buffer` keep the first piece while the thread does other things? |
| **C — Many incomplete clients** | some clients silent, some half-sent, some complete | Does every `Connection` keep its own state, without mixing them up? |
| **D — Partial writes** | a big response to a client that doesn't read | Does `bytes_written` remember the unsent part and resume later? |

---

# Part 10 — Concept check

Try answering these in your own words (they're this week's success criteria):

1. Where does Month 2 Pulse remember "this client has sent `GET /hel` so far"? Why does that stop working with one thread?
2. What goes into a `Connection`, and which Month 2 local variable does each member replace?
3. What is a state machine? What are a Pulse connection's states, and what moves it from one to the next?
4. Why can't the server assume one `read()` is one request? What happens to `"GET /hel"` between visits now?
5. What does `write()` returning *less* than you asked for mean? What does `bytes_written` do about it?
6. Why must the listening socket be non-blocking too?
7. Why does this week's loop use 100% CPU, and what will fix it?
8. When is a connection finished, and how is it cleaned up without leaking the fd?
