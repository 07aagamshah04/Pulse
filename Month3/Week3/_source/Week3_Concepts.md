---
title: "Pulse — Month 3, Week 3: Concepts"
subtitle: "Stop asking every socket. Let the kernel tell us which ones are ready: poll() and the event loop"
---

<style>
details { background:#fafafa; border:1px solid #ddd; border-radius:6px; padding:0.3em 1.2em 1em; margin:1.2em 0; }
details[open] { padding-bottom:1.2em; }
summary { cursor:pointer; font-weight:600; padding:0.8em 0; color:#444; }
.big { background:#fff8e1; border:2px solid #f0c040; border-radius:8px; padding:1em 1.4em; margin:1.4em 0; font-size:1.05em; }
</style>

# The whole week in one paragraph

Week 2's Pulse already does the hard part: **one thread serves every client**, and each client's progress lives in its own `Connection`. But it has one big flaw, which you saw in Week 2 Experiment A: **100% CPU while nobody is sending anything.** The loop keeps visiting every socket and asking "anything yet?", getting `EAGAIN` hundreds of thousands of times a second. This week we stop asking. Instead, we hand the kernel **the list of all our sockets** and say: "**put me to sleep, and wake me up the moment any of these is ready.**" That call is **`poll()`**. When it returns, it tells us *which* sockets are ready, and we visit only those. The `Connection`, `handle_read()` and `handle_write()` from Week 2 stay almost the same. Only the "who do we visit, and when" part of `run()` changes. The result is the classic **event loop**: the design inside nginx, Node.js and Redis.

**How to read this doc:** the main text explains each idea in plain words, through Pulse's own code. Grey **"▶ … (optional)"** boxes hold extra detail.

| Part | The Pulse question it answers |
|---|---|
| 0 | Where are we in Month 3, and what's still broken? |
| 1 | Where exactly does Week 2's Pulse burn the CPU? |
| 2 | What is I/O multiplexing, and what does `poll()` do? |
| 3 | How do we use `poll()`: `struct pollfd`, `events`, `revents`, the flags |
| 4 | Which sockets do we ask about, and for what? (and the `POLLOUT` trap) |
| 5 | "Ready" doesn't mean "done": why we still need non-blocking sockets and buffers |
| 6 | The new `run()`: Pulse's event loop |
| 7 | `/slow` and the event loop |
| 8 | Month 2 vs Week 2 vs Week 3 |
| 9 | The experiments this week |
| 10 | Concept check |

---

# Part 0 — Where we are

| Step | Question | Answer | Status |
|---|---|---|---|
| **Goal** | Serve many clients with **one thread** instead of one thread each (Month 2 cost ~49 KB per client, mostly for sleeping threads) | | |
| **Week 1** | Can the thread avoid getting stuck on one client? | `O_NONBLOCK`: `read()` says `EAGAIN` instead of waiting | ✔ |
| **Week 2** | If the thread walks away mid-request, where is the client's progress kept? | The `Connection` object + state machine | ✔ (9 / 9 in Exp C) |
| **Week 3** | How does the thread know **when** to come back to a client, without asking non-stop? | **`poll()`**: the kernel tells us | this week |

<div class="analogy">
<b>The restaurant, continued:</b> Week 2's waiter has an order slip on every table (the <code>Connection</code>). But the waiter <b>runs round every table non-stop</b>, asking "do you need anything?", even when nobody does. Exhausting. Week 3 puts a <b>bell on every table</b>. The waiter sits down and rests until a bell rings, then goes <b>only</b> to the tables that rang.
</div>

---

# Part 1 — Where Week 2's Pulse burns the CPU

From Week 2, Experiment A (one silent `nc` client connected, nothing else happening):

```
    PID USER      PR  NI    VIRT    RES    SHR S  %CPU
   1096 aagam     20   0    7052   3840   3712 R 100.0
```

State `R` (running) and 100% CPU, for a server doing nothing useful. Here's where that time goes, in [src/event_loop_server.cpp](../../src/event_loop_server.cpp):

```cpp
void EventLoopServer::run()
{
    for (;;)
    {
        accept_new_clients();                 // accept() -> EAGAIN, nobody new
        for (auto &entry : connections_)
        {
            if (conn.state == ConnState::Reading)
                handle_read(conn);            // read() -> EAGAIN, nothing new
            ...
        }
        ...
    }                                         // ...and again, immediately, forever
}
```

and inside `handle_read()`, the comment already says it:

```cpp
if (!got_bytes && !conn.peer_closed)
{
    return; // nothing new since the last visit (a silent client) — the busy loop's ~100% CPU, spent right here
}
```

Every round of the loop is two system calls (`accept` and `read`) that both answer "nothing". With nothing to wait on, the loop starts the next round straight away, hundreds of thousands of times a second. That's Week 1, Experiment B (busy polling) all over again, now inside Pulse.

### What we really want

Remember Week 1, Experiment B's three options:

| | CPU while idle | Reacts to data | Watches many sockets? |
|---|---|---|---|
| Blocking `read()` (Months 1–2) | **0%** (asleep in `wait_woken`) | **instantly** | **no**, only one |
| Busy polling (Week 2's loop) | 100% | instantly | yes |
| **What we want** | **0%** | **instantly** | **yes** |

Blocking `read()` got the first two right: the **kernel** put the thread to sleep and woke it the moment data arrived. Its only problem was that it could wait on **one** socket. We want exactly that behaviour, but for **all** of Pulse's sockets at once.

<div class="big">
<b>The idea of the week:</b> blocking <code>read()</code> = "sleep until <b>this one</b> socket has data". <code>poll()</code> = "sleep until <b>any of these</b> sockets is ready, and tell me which ones".
</div>

---

# Part 2 — I/O multiplexing and `poll()`

**I/O multiplexing** is a big name for a simple idea: **one thread watches many sockets** (file descriptors) at the same time. "Multiplexing" just means "many things sharing one channel": many sockets sharing one thread.

The only party that knows when bytes arrive on a socket is the **kernel**. It receives the network packets and fills each socket's receive buffer. So the only efficient way to watch many sockets is to ask the kernel to do the watching:

```
Pulse:   "Here's my list: fd 3 (the door), fd 4, fd 5, fd 6.
          Wake me when any of them has something for me."
            │
            ▼
Kernel:  puts Pulse's thread to SLEEP (0% CPU, state S)
            │
            │   ... time passes; nothing happens; Pulse uses no CPU ...
            │
            │   bytes arrive for fd 5
            ▼
Kernel:  wakes the thread: "fd 5 is ready to read."
            │
            ▼
Pulse:   handle_read(fd 5's Connection), then hands over the list again
```

That's `poll()`. One call, many sockets, and the thread **sleeps** inside it until something happens. While it sleeps, `ps` will show state `S`, just like the blocking server in Week 1, but now it's waiting on **all** the clients at once.

<div class="analogy">
<b>Analogy:</b> Week 1's blocking <code>read()</code> was standing at <b>one</b> mailbox. Busy polling was running between all the mailboxes non-stop. <code>poll()</code> is asking the post office: "here are all my mailbox numbers. Ring my doorbell when a letter lands in <b>any</b> of them, and tell me which ones." Then you sleep until the bell rings.
</div>

---

# Part 3 — Using `poll()`

### The list: an array of `struct pollfd`

For each socket you want watched, you fill in one small struct:

```cpp
struct pollfd {
    int   fd;       // WHICH socket                      (you fill this in)
    short events;   // WHAT you want to know about it     (you fill this in)
    short revents;  // WHAT actually happened             (the KERNEL fills this in)
};
```

Think of it as a form with a question part and an answer part:

- **`events`** is **your question**: "tell me when this socket is readable" (`POLLIN`) or "…writable" (`POLLOUT`).
- **`revents`** ("returned events") is **the kernel's answer**, written into the same struct when `poll()` returns.

### The call

```cpp
int n = poll(fds, count, timeout_ms);
```

- `fds`, `count`: your array and how many entries are in it.
- `timeout_ms`: the longest to sleep. **`-1` = sleep for as long as it takes.** `0` = don't sleep at all (just check). `1000` = at most 1 second.
- Returns:
  - **`n > 0`**: `n` sockets have something in `revents`. Go and look.
  - **`0`**: the timeout ran out and nothing happened.
  - **`-1`**: check `errno`. **`EINTR`** = a signal woke it early, so just call `poll()` again. This is the "`EINTR` comes back in Week 3" promised in Week 1: `poll()` is a call that **waits**, so a signal can interrupt it.

### The flags

| Flag | In `events` (you ask) | In `revents` (kernel says) | What Pulse does |
|---|---|---|---|
| **`POLLIN`** | "tell me when it's readable" | "a `read()` won't block now" | listening socket: someone's at the door, so `accept()`. Client: `handle_read()` |
| **`POLLOUT`** | "tell me when it's writable" | "a `write()` won't block now: there's room in the send buffer" | `handle_write()` |
| **`POLLERR`** | (always reported, no need to ask) | "an error happened on this socket" | close the connection |
| **`POLLHUP`** | (always reported) | "hang-up: the connection is closed" | read what's left, then close |
| **`POLLNVAL`** | (always reported) | "that fd isn't even open": **a bug in our code** | log it loudly; remove it |

### A Pulse example

Say Pulse has the door and three clients:

```
fd 3  listening socket                 -> events = POLLIN
fd 4  silent nc client     (Reading)   -> events = POLLIN
fd 5  sent "GET /hel"      (Reading)   -> events = POLLIN
fd 6  sending /big, stuck  (Writing)   -> events = POLLOUT
```

Pulse calls `poll(fds, 4, -1)` and **sleeps**. Then the rest of `fd 5`'s request (`"lo HTTP/1.1..."`) arrives. The kernel wakes Pulse, and `poll()` returns `1`:

```
fd 3  revents = 0          nobody new at the door      -> skip
fd 4  revents = 0          nc still silent             -> skip   (no read(), no EAGAIN!)
fd 5  revents = POLLIN     bytes arrived               -> handle_read(fd 5)
fd 6  revents = 0          send buffer still full      -> skip
```

**Only `fd 5` is visited.** `fd 4` (the silent client) costs **nothing**: no `read()`, no `EAGAIN`, no CPU. That's the whole win.

---

# Part 4 — What do we ask about each socket?

### The state machine decides

Week 2's `state` member answers this directly:

| What it is | What we ask (`events`) | Why |
|---|---|---|
| listening socket | `POLLIN` | "a new client is waiting at the door" |
| `Connection` in **Reading** | `POLLIN` | we're waiting for request bytes |
| `Connection` in **Writing** | `POLLOUT` | we're waiting for room in the send buffer |
| `Connection` in **Closed** | (not in the list) | it's about to be removed |

So each time round the loop, we **build the list from the connections**: one `pollfd` per `Connection`, with `events` chosen by its state.

### The `POLLOUT` trap

This one's important enough that the Month 3 spec calls it out as a design rule.

**A connected TCP socket is almost always writable.** Its send buffer is usually nearly empty, so `write()` would not block. Remember Experiment D: the very first `write()` of `/big` took 2.6 MB at once. Only a big response to a slow client ever fills it.

So if we asked for `POLLOUT` on **every** connection, all the time:

```
poll()  -> returns immediately: "fd 4 is writable! fd 5 is writable! ..."
we have nothing to write -> nothing to do
poll()  -> returns immediately again: "writable!" ...
```

`poll()` would never sleep, and we'd be back to **100% CPU busy looping**, just with `poll()` instead of `read()`.

<div class="big">
<b>The rule:</b> ask for <code>POLLOUT</code> <b>only while there is something waiting to be written</b> (state <code>Writing</code>). Once <code>output_buffer</code> is fully sent, stop asking. In Pulse that falls out of the state machine for free: <code>Writing</code> → <code>POLLOUT</code>, everything else → no <code>POLLOUT</code>.
</div>

<div class="analogy">
<b>Analogy:</b> asking for <code>POLLOUT</code> all the time is telling the post office "ring my bell whenever my outgoing mail slot has room". The slot almost always has room, so the bell rings non-stop, and you never get to sleep. Only ask when you actually have letters waiting to go out.
</div>

---

# Part 5 — "Ready" doesn't mean "done"

This is the subtle part of the week. **`poll()` reports readiness, not completion.**

- **`POLLIN`** means "a `read()` won't block right now". It does **not** mean a whole HTTP request has arrived. It might be 8 bytes, `"GET /hel"`, exactly like Week 2 Experiment B.
- **`POLLOUT`** means "a `write()` won't block right now: there's *some* room". It does **not** mean the whole 16 MB of `/big` will fit. Experiment D's writes took 47 KB here, 2.6 MB there.

So everything from Weeks 1 and 2 is still needed:

| We still need… | Because… | From |
|---|---|---|
| **non-blocking sockets** | `handle_read()` reads *until `EAGAIN`*: after the ready bytes are gone, the next `read()` must say "nothing more", not **block the whole server**. Same for `write()` and the `accept()` loop | Week 1 |
| **`input_buffer` + the parser's `Incomplete`** | `POLLIN` can mean half a request | Week 2 |
| **`output_buffer` + `bytes_written`** | `POLLOUT` can mean room for only part of the response | Week 2 |
| **the `EAGAIN` / `EINTR` / real-error rules** | readiness can turn out to be wrong (e.g. a client that connected then reset before `accept()`) | Week 1, Exp C |

<div class="big">
<b>How the three weeks fit together:</b><br>
<code>poll()</code> tells us <b>when</b> to visit a connection (Week 3).<br>
Non-blocking sockets make sure a visit can <b>never get stuck</b> (Week 1).<br>
The <code>Connection</code> remembers <b>where we were</b> between visits (Week 2).<br>
Take away any one of them and the single-thread server breaks.
</div>

That's why the spec says `poll()` and non-blocking sockets are **complementary**. Neither one is enough alone.

---

# Part 6 — The new `run()`: Pulse's event loop

### Week 2 vs Week 3, side by side

```
WEEK 2 (busy loop)                        WEEK 3 (event loop)
──────────────────                        ───────────────────
loop forever:                             loop forever:
                                              build the pollfd list:
                                                  door (fd 3)       -> POLLIN
                                                  each Connection   -> POLLIN or POLLOUT (by state)
                                              poll(list, -1)        <- SLEEP here until something is ready
    accept until EAGAIN                       if the door has POLLIN:   accept until EAGAIN
    for EVERY connection:                     for each connection with revents != 0:
        Reading -> handle_read                    POLLIN  (or HUP/ERR) -> handle_read
        Writing -> handle_write                   POLLOUT (or HUP/ERR) -> handle_write
    remove Closed ones                        remove Closed ones
```

What changes is **only the top part: who gets visited, and when.**

- **`handle_read()`, `handle_write()`, `start_response()`, `close_connection()`, the `Connection` struct, the parser, the router:** all stay as they are.
- `poll()` sits at the top of each round. That's the only place the thread ever sleeps.

That's why Week 2 came before Week 3: the `Connection` code didn't care *how* it gets called, so swapping the busy loop for `poll()` is a small change.

### One round, in plain words

1. **Build the list.** One `pollfd` for the door, one per `Connection` (events by state).
2. **Sleep in `poll()`**, until at least one socket is ready. `EINTR` → just go round again.
3. **Look at each `revents`:**
   - the door → `accept()` until `EAGAIN` (several clients may be waiting);
   - a client with `POLLIN` → `handle_read()`;
   - a client with `POLLOUT` → `handle_write()`;
   - `POLLHUP` / `POLLERR` → let `handle_read()`/`handle_write()` find out what happened (they already handle `0` and real errors), or close.
4. **Remove `Closed` connections** (same separate pass as Week 2).
5. Go to 1.

### Why rebuild the list every round?

Connections come and go, and they change state (`Reading` → `Writing`), which changes what we ask for. Rebuilding a small `std::vector<pollfd>` each round is the simplest correct way. The cost of that (and the kernel scanning the whole list every call) is exactly the weakness of `poll()` that **Month 4's `epoll`** fixes.

### Timeout: `-1` for now

With `-1`, `poll()` sleeps until a socket is ready, however long that takes. That's what we want: an idle Pulse should use **0% CPU**. A finite timeout (e.g. 1000 ms) is only needed when the loop has *time-based* work to do, like closing clients that have been silent for 60 seconds. That's an "idle timeout", optional and not part of this week.

---

# Part 7 — `/slow` and the event loop

Week 2, Experiment E showed it: `/slow` calls `sleep(5)` **on the only thread**, and `/hello` had to wait **4.8 seconds**. `poll()` doesn't change that at all, because the thread isn't stuck in `poll()` or `read()`, it's stuck in **our own handler**.

The spec's instruction for Month 3 is: **don't let `/slow` sleep inside the event loop.** We'll handle it when we build: in loop mode, `/slow` either won't be registered, or will be changed so it can't freeze the loop. Experiment D (mixed workload) then checks that no single connection can block everyone.

This is a lasting rule for event-loop servers, not just a Pulse quirk:

<div class="big">
<b>Never block the event loop.</b> Every handler must be quick: no <code>sleep()</code>, no heavy calculation, no slow file or database call. Non-blocking <i>sockets</i> don't make <i>your code</i> non-blocking. (Real servers move slow work to worker threads. That's <b>Month 5</b>.)
</div>

---

# Part 8 — Month 2 vs Week 2 vs Week 3

| | Month 2 | Month 3, Week 2 | Month 3, Week 3 |
|---|---|---|---|
| Threads | 1 per client | **1** | **1** |
| A client's progress lives in | its thread's stack | a `Connection` | a `Connection` |
| Who decides when to visit a client | the kernel wakes that client's thread | **nobody: visit everyone, non-stop** | **the kernel, via `poll()`** |
| Where the thread waits | each thread in its own `read()` | **never** | **in `poll()`, on all sockets at once** |
| CPU with idle clients | ~0% | **~100%** | **~0%** (expected) |
| Silent client costs | a whole thread (~49 KB) | a `Connection` + constant `EAGAIN`s | a `Connection` + one `pollfd` entry |
| Slow handler (`/slow`) | only its own client waits | everyone waits | everyone waits |

---

# Part 9 — The experiments this week

Full commands, predictions and results will go in **notes.html**, as before.

| Experiment | What we'll do | The Pulse question |
|---|---|---|
| **A — Slow client, Month 1 vs 2 vs 3** | a silent `nc`, then `curl /hello`, on all three versions | Does the active request finish without waiting for the silent one? And at what CPU and thread cost? |
| **B — Many idle connections** | `hold_connections.py` with 100, 500, 1,000+ idle clients, Month 2 vs Month 3 | Threads, fds, memory (RSS) and CPU: what does each idle client cost now? |
| **C — Slow requests** | several clients each sending their request very slowly, piece by piece | Do the others keep making progress? |
| **D — Mixed workload** | idle + normal + fragmented + (the changed) `/slow`, all at once | Can any single connection block the event loop? |

The headline number to watch: **Week 2's 100% CPU when idle should drop to about 0%.**

---

# Part 10 — Concept check

Try answering these in your own words (they're this week's success criteria):

1. Why does non-blocking I/O on its own lead to busy polling? Where exactly did Week 2's Pulse burn its CPU?
2. What does "I/O multiplexing" mean?
3. What does `poll()` do? What do `fd`, `events` and `revents` mean?
4. What do `POLLIN` and `POLLOUT` mean? What does each one make Pulse do?
5. Why should `POLLOUT` be asked for **only** when there's something to write? What happens if you ask all the time?
6. `poll()` said a socket is readable. Does that mean a whole request has arrived? Why do we still need non-blocking sockets and the `Connection`'s buffers?
7. Why can a blocking handler (like `/slow`) still freeze the whole event loop, even with `poll()`?
