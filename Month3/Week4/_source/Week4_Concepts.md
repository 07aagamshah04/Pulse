---
title: "Pulse — Month 3, Week 4: Concepts"
subtitle: "select(), the cracks left in our event loop, and measuring Month 1 vs 2 vs 3 honestly"
---

<style>
details { background:#fafafa; border:1px solid #ddd; border-radius:6px; padding:0.3em 1.2em 1em; margin:1.2em 0; }
details[open] { padding-bottom:1.2em; }
summary { cursor:pointer; font-weight:600; padding:0.8em 0; color:#444; }
.big { background:#fff8e1; border:2px solid #f0c040; border-radius:8px; padding:1em 1.4em; margin:1.4em 0; font-size:1.05em; }
</style>

# The whole week in one paragraph

After Week 3, Pulse does what Month 3 promised. **One thread, `poll()`, 2,000 idle clients, 0% CPU, ~7 KB per client** instead of Month 2's ~48 KB and a thread each. Week 4 has three jobs, and none of them is "add a big new feature":

1. **Learn `select()`**, the older way of asking the kernel the same question `poll()` asks. Seeing *why* it was replaced explains `poll()`'s design, and seeing what `poll()` *still* does badly explains why Month 4 brings `epoll`.
2. **Find the cracks** left in Pulse's event loop and close them. The biggest one: when Pulse runs out of file descriptors, `poll()` wakes it up over and over, **so it busy-loops again, the exact problem Week 3 just fixed.**
3. **Measure honestly:** Month 1 vs Month 2 vs Month 3, in one sitting, with the same tools, and with the client's CPU visible too.

**How to read this doc:** the main text explains each idea in plain words, through Pulse's own code and numbers. Grey **"▶ … (optional)"** boxes hold extra detail.

| Part | The Pulse question it answers |
|---|---|
| 0 | Where are we, and what's left for Month 3? |
| 1 | What is `select()`, and how would Pulse use it? |
| 2 | Why would `select()` break on Week 3's Experiment B? (the 1,024 wall) |
| 3 | `select()` vs `poll()`, side by side |
| 4 | What do *both* still waste, and why is `epoll` next? |
| 5 | The cracks in Pulse's loop: disconnects, bad requests, and the **EMFILE trap** |
| 6 | Measuring fairly: what Month 2 Week 4 taught us about benchmarks |
| 7 | Month 1 vs Month 2 vs Month 3: what we know, and what we'll measure |
| 8 | What we'll build this week |
| 9 | The experiments this week |
| 10 | Concept check |

---

# Part 0 — Where we are

| Step | Question | Answer (measured) | Status |
|---|---|---|---|
| **Goal** | Serve many clients with **one thread**, not one thread each | | |
| **Week 1** | Can the thread avoid getting stuck on one client? | `O_NONBLOCK`: `read()` says `EAGAIN` instead of waiting | ✔ |
| **Week 2** | Where is a client's progress kept between visits? | the `Connection` + state machine (9 / 9) | ✔ |
| **Week 3** | How does the thread know **when** to visit, without spinning? | `poll()`: idle CPU **99.7% → 0%** at 2,000 clients | ✔ |
| **Week 4** | Is the loop **solid** (no hidden way back to busy-looping or leaks)? How does it compare with Month 1 and 2 **under load**? And what's its limit? | this week | |

Week 3's headline, from Experiment B:

| At 2,000 idle clients | Month 2 | Month 3 (`poll`) |
|---|---|---|
| threads | 2,001 | **1** |
| open fds | 2,005 | 2,005 |
| whole-system memory per client | 48.3 KB | **7.2 KB** |
| Pulse CPU while idle | 0.0% | 0.0% |

What we **haven't** measured yet: how fast Month 3 serves **busy** traffic (requests per second, p50/p99), compared with Month 1's ~14,000 req/s and Month 2's ~8,500 req/s. That's this week's benchmark.

---

# Part 1 — `select()`: the older way to ask the same question

`select()` (1983, from BSD Unix) and `poll()` (1986, from System V Unix) answer **the same question**: *"Here are my sockets. Put me to sleep until one of them is ready, then tell me which."* Both are **readiness notification**: they say *"you can read now without blocking"*, never *"the whole request is here"* (Week 3, Part 5).

The difference is **how you describe the list**.

### `poll()` (what Pulse uses): an array of small structs

```cpp
pollfd{ fd = 3, events = POLLIN,  revents = ? }   // the door
pollfd{ fd = 5, events = POLLIN,  revents = ? }   // a Reading client
pollfd{ fd = 7, events = POLLOUT, revents = ? }   // a Writing client
```

### `select()`: three **bitmaps** of fds

An `fd_set` is a row of **1,024 bits**, one for each possible fd number 0 to 1023. Bit *n* = 1 means "I'm interested in fd *n*". You pass up to three of them:

```
readfds:   0 0 0 1 0 1 0 0 0 0 ...   (bits 3 and 5)  "tell me when fd 3 or fd 5 is readable"
writefds:  0 0 0 0 0 0 0 1 0 0 ...   (bit 7)         "tell me when fd 7 is writable"
exceptfds: (rarely used: urgent TCP data, not errors)
```

There's no `revents`. **`select()` overwrites the bitmaps you gave it**: when it returns, only the bits of the *ready* fds are still 1.

### The four macros, and Pulse's loop written with them

| Macro | Means |
|---|---|
| `FD_ZERO(&set)` | clear all 1,024 bits |
| `FD_SET(fd, &set)` | set fd's bit: "I'm interested in fd" |
| `FD_ISSET(fd, &set)` | after `select()`: is fd's bit still 1, meaning it's ready? |
| `FD_CLR(fd, &set)` | clear one bit |

Here is what Week 3's `run_poll_loop()` steps 1–3 would look like with `select()`:

```cpp
fd_set readfds, writefds;
FD_ZERO(&readfds);                      // 1. build the "list", from zero, EVERY round
FD_ZERO(&writefds);
FD_SET(listen_fd, &readfds);            //    the door -> readable?
int max_fd = listen_fd;
for (auto &[fd, conn] : connections_) {
    if (conn.state == ConnState::Writing) FD_SET(fd, &writefds);   // same POLLOUT rule!
    else                                  FD_SET(fd, &readfds);
    max_fd = std::max(max_fd, fd);
}

// 2. sleep. First argument: "the highest fd + 1": the kernel checks bits 0 .. max_fd
int ready = select(max_fd + 1, &readfds, &writefds, nullptr, nullptr);   // nullptr = wait forever (poll's -1)

// 3. visit the ready ones
if (FD_ISSET(listen_fd, &readfds)) accept_new_clients();
for (auto &[fd, conn] : connections_) {
    if (FD_ISSET(fd, &readfds))  handle_read(conn);
    if (FD_ISSET(fd, &writefds)) handle_write(conn);
}
```

Everything Pulse learned still applies: the `Connection`, the state machine, `handle_read`/`handle_write`, and the "ask for writable only while Writing" rule. **Only the way of writing down the list changes.**

### The timeout: `struct timeval`

`poll()` takes milliseconds (`-1` = forever, `0` = don't wait). `select()` takes a pointer to a `struct timeval { seconds, microseconds }`:

| You pass | Meaning | `poll()` equivalent |
|---|---|---|
| `nullptr` | wait forever | `-1` |
| `{0, 0}` | don't wait at all, just check | `0` |
| `{1, 500000}` | wait at most 1.5 s | `1500` |

One more trap: on Linux, `select()` **also overwrites the timeval** with the time left. So, like the bitmaps, you have to set it again before every call.

<div class="analogy">
<b>The restaurant, continued:</b> <code>poll()</code> is the waiter handing the kitchen a <b>list of table numbers</b>, each with a note ("water?" / "bill ready?"). <code>select()</code> is a <b>printed seating chart with exactly 1,024 seats</b>: the waiter ticks the seats to watch, and the kitchen hands the chart back with only the ready seats still ticked, so the waiter has to print a fresh chart every time. And table 1,025? <b>It isn't on the chart.</b>
</div>

---

# Part 2 — The 1,024 wall: why `select()` would break on Experiment B

An `fd_set` has room for fds **0 to 1023**. That size is fixed when glibc is compiled: `FD_SETSIZE = 1024`. It can't grow at run time.

Now look at Week 3's Experiment B:

```text
===== N = 2000 held connections =====
open fds                   5        2005           5            2000       1.0
```

Pulse had 2,005 open fds, so its newest clients had **fd numbers up to 2004**. With `select()`:

- `FD_SET(1500, &readfds)` writes **bit 1500 of a 1,024-bit array**: that's outside the array, into whatever memory comes next. That's a **memory-corruption bug**, not just "doesn't work".
- With modern glibc and `_FORTIFY_SOURCE` (on by default in Ubuntu's g++ whenever you optimize, `-O1` and up), the macro checks this and **kills the program**: `*** bit out of range 0 - FD_SETSIZE on fd_set ***: terminated` (Experiment E shows both versions).

So a `select()` Pulse would **crash, or silently corrupt memory, at its 1,021st client**, long before the 10,240 `ulimit`. `poll()` has no such wall. Its array is as long as you make it, which is why Week 3 handled 2,000 clients without noticing.

It isn't about *how many* fds you watch, but about the **fd number**. Even a server watching only 3 sockets breaks if one of them happens to be fd 1,100 (say, because the process opened lots of files). This is the main reason real servers moved off `select()`.

▶ We'll **see** this in Experiment E with a tiny standalone program, not by building a whole `select()` Pulse: the spec says *"Do not build a second full server using `select()`."*

<details>
<summary>▶ Why does select() look like this at all? (optional)</summary>

In 1983, a process could have at most 20 or so open files. A fixed bitmap was the simplest, smallest and fastest way to pass a set of small numbers to the kernel: 1,024 bits is just 128 bytes. The kernel can check "which of these are ready" with fast bit operations. It was a good design for its time. The limits only hurt once servers wanted thousands of connections, which is the "C10K problem" people wrote about around 1999, and which `poll()` and later `epoll` were used to solve.

</details>

---

# Part 3 — `select()` vs `poll()`, side by side

| | `select()` | `poll()` (Pulse) |
|---|---|---|
| How you describe the list | three bitmaps (`fd_set`): read / write / except | one array of `pollfd {fd, events, revents}` |
| Biggest fd it can handle | **1,023** (`FD_SETSIZE`) | any fd you can open (up to `ulimit -n`) |
| Size it sends to the kernel | always 3 × 128 bytes, scanned up to `max_fd` | 8 bytes × number of fds (2,001 × 8 = **16 KB** at 2,000 clients) |
| Is your input destroyed? | **yes**: bitmaps and timeout overwritten → rebuild every call | no: `events` is kept, the answer goes into `revents` |
| Errors / hang-ups | not reported directly: shows up as "readable" and `read()` tells you | `POLLERR`, `POLLHUP`, `POLLNVAL` in `revents` |
| Timeout | `struct timeval` (µs), overwritten | `int` milliseconds |
| Finding the ready ones afterwards | check `FD_ISSET` for **every** fd | check `revents` of **every** entry |
| What kind of tool | readiness notification | readiness notification |

In Pulse's case, the "rebuild every call" difference matters less than it looks: **`run_poll_loop()` rebuilds its `pollfd` list every round anyway**, because connection states change (Reading → Writing). So the real wins of `poll()` for Pulse are **no 1,024 wall** and **clearer error reporting**.

---

# Part 4 — What *both* still waste, and why `epoll` is next

Look again at what Pulse does **every round** in Week 3 with 2,000 idle clients, when **one** `curl /hello` arrives:

| Step | Work done | For |
|---|---|---|
| 1. Build the list | 2,001 `pollfd`s written | 1 ready socket |
| 2. `poll()` | 16 KB copied into the kernel; the kernel checks **all 2,001** sockets and hooks itself onto each one's wait queue to sleep, then unhooks from all 2,001 when it wakes | 1 ready socket |
| 3. Visit | Pulse loops over **all 2,001** `revents` to find the one that isn't 0 | 1 ready socket |

So every wake-up costs work **proportional to the total number of clients**, even though almost all of them are idle. Week 3's Experiment C woke Pulse **40 times per slow request**. With 2,000 idle clients also connected, each of those 40 wake-ups would mean scanning all 2,000 entries, three times.

At 2,000 clients it's still cheap. We saw 0.0% CPU while idle, because when nothing happens, `poll()` just sleeps. The cost only shows up when **many connections are open AND traffic is flowing**. That's what this week's Experiment B (responsiveness) and C (throughput) look at.

### The idea behind `epoll` (Month 4, motivation only)

The waste comes from one thing: **the kernel forgets the list after every call.** Pulse has to hand over the whole list again, and the kernel has to check it all again, every time.

`epoll` changes the deal:

1. **Register each socket once** (when it's accepted), and the kernel *remembers* the list.
2. When a packet arrives, the kernel itself puts that socket on a **"ready" list**.
3. `epoll_wait()` hands back **only the ready sockets**: 1, not 2,001.

So the cost per wake-up depends on **how many are ready**, not on how many are connected.

<div class="analogy">
<b>The restaurant:</b> <code>poll()</code>/<code>select()</code>: every time the waiter sits down, they hand the kitchen the <b>full list of 2,000 tables</b>, the kitchen checks every table, and hands back the whole list with one table marked. <code>epoll</code>: tables are <b>registered once</b> at the door; when a table rings, its number goes onto a <b>short "needs you" board</b>, and the waiter reads only the board.
</div>

We **don't** build `epoll` this month (spec, section 5). Month 4 starts with this exact question: *at what number of connections does `poll()`'s "scan everything" start to hurt Pulse?*

---

# Part 5 — The cracks in Pulse's loop

The spec's Week 4 job: *"ensure connection cleanup is reliable… error and hangup events are handled… tests for disconnects and malformed requests."* Here is what can go wrong in **today's** [event_loop_server.cpp](../../src/event_loop_server.cpp), and what is already handled.

### 5a. A client disconnects in the middle (already handled, not yet tested)

| When the client leaves | What the kernel says | What Pulse does now |
|---|---|---|
| before sending anything | `POLLIN`, then `read()` = 0 | `handle_read`: `peer_closed`, parser says Incomplete → close ("client closed before completing a request"). Seen in Week 3 Exp A's log |
| halfway through a request (`"GET /hel"` then gone) | `POLLIN`, `read()` = 0 | same path → close |
| while Pulse is sending a big response (`/big`) | `POLLOUT`/`POLLERR`, then `write()` = -1 with **`EPIPE`** or **`ECONNRESET`** | `handle_write`: real error → close. And **`SIGPIPE` is ignored** (main.cpp, since Month 2 Week 2), otherwise writing to a closed socket **kills the whole server**, with every client on it |
| the cable is pulled (no goodbye at all) | **nothing**, ever | **not handled**: see 5d |

In every case the `Connection` becomes `Closed`, and `remove_closed_connections()` frees it and its fd (Week 3 Exp B: all fds back to 5 afterwards). This week we **test** these paths on purpose, especially "disconnect during a 16 MB `/big` write", which no experiment has done yet.

### 5b. Malformed requests (already handled, not yet tested on the loop)

`handle_read` → parser says **Malformed** → `start_response(400)` → Writing → close. And a request bigger than `kMaxRequestSize` (1 MiB) gets an error instead of growing `input_buffer` forever. Month 1 tested these on the blocking server. This week we test them on the **event loop**, because there the question is also *"does one bad client hurt anyone else?"*

### 5c. The EMFILE trap: how `poll()` can busy-loop again (**not handled**)

This is the one real bug left. Follow it step by step:

1. Pulse has used all its fds (`ulimit -n`, 10,240 here). A new client connects. The kernel finishes the TCP handshake on its own and puts the client in the **listen queue** (the backlog from Month 1).
2. `poll()` says the door is **ready** (`POLLIN`: someone is waiting).
3. `accept()` fails with **`EMFILE`** ("too many open files"). The client **stays in the queue**.
4. Back to `poll()`. The door is **still ready**, because the client is still waiting, so `poll()` returns **immediately**.
5. `accept()` → `EMFILE` again → back to step 4. **Forever, as fast as the CPU allows.**

That's the Week 2 busy loop again: **100% CPU, state `R`**. And it happens exactly when the server is already under the most pressure. The comment in [`accept_new_clients()`](../../src/event_loop_server.cpp#L316-L322) already describes it. We only made sure the log isn't flooded (`accept_failing_`). The CPU still spins.

It's the same mistake as the `POLLOUT` trap (Week 3, Part 4): **asking the kernel about something that is always "ready" but that we can't act on.** The fix follows the same rule:

> **Don't ask about the door while you can't accept.**

While `accept()` is failing with `EMFILE`, leave the door **out** of the `pollfd` list (or ask for `events = 0`). Put it back when a connection closes and frees an fd. Also give `poll()` a timeout (say 1 s) while the door is paused, so Pulse retries even if no connection closes.

We'll **reproduce the bug first** (lower the limit with `ulimit -n 64` so it's easy to hit), watch `R` and ~100% CPU, then fix it and watch it go back to `S` in `do_sys_poll`.

<details>
<summary>▶ How do real servers handle EMFILE? (optional)</summary>

Two common answers:

- **Pause the door** (what we'll do): stop watching the listening socket for a while. nginx does this: it logs "accept() failed (24: Too many open files)" and disables accepting for a short time.
- **The spare-fd trick** (libev, and Node.js through libuv): keep one fd open for nothing, e.g. `open("/dev/null")`. On `EMFILE`, close it, `accept()` the waiting client, **close that client straight away**, and reopen the spare. The client gets a clean "connection closed" instead of hanging in the queue.

Either way, the rule is the same: **never leave something in the poll list that is ready but that you can't act on.**

</details>

### 5d. Silent clients hold an fd forever (known limit, not this month)

A client that connects and never sends anything keeps its `Connection` and fd **forever**. Pulse never times it out. Week 3 showed that this costs no CPU and only ~7 KB. But each one uses **1 of the 10,240 fds**. So 10,240 silent connections, which is easy for an attacker to open (the "Slowloris" attack), would fill every slot and bring us straight into 5c.

Real servers close a connection that has been idle too long (nginx's default `client_header_timeout` is 60 s). Doing that needs a `last_activity` time in the `Connection` and a `poll()` timeout to check it. The spec lists `last_activity` as optional. We'll **note it as a known limit** in the README rather than add it now, to keep Month 3's scope.

---

# Part 6 — Measuring fairly (what Month 2 Week 4 taught us)

The spec's benchmark rules, and the reason behind each, from our **own** past mistakes:

| Rule | Why: what happened to Pulse |
|---|---|
| Month 1, 2 and 3 **in one sitting**, back to back | the same Month 2 code gave ~3,200 req/s one day and ~8,500 the next (WSL2 on a laptop). Numbers from different days can't be compared |
| Same `-n`, `-c`, route (`/hello`), and Release build for all three | otherwise you're comparing settings, not servers |
| Pulse's log to **`/dev/null`** | logging to the OneDrive folder capped Pulse at ~1,180 req/s instead of ~4,300 (Month 2 Week 2) |
| Record the **client's** CPU too (`ab%`) | `ab` is **single-threaded**. In Month 2 Week 4 it sat at **99%**, so the "req/s" we saw was *ab's* limit, not Pulse's |
| Look at p50 **and** p99, not just req/s | Month 1 had a high req/s but a ~1 s worst case at 200 clients (the listen queue overflowed) |

Month 2's `bench.sh` already does all of this: req/s, p50/p95/p99/max, Pulse's CPU, the thread count, RSS and `ab%`. It finds Pulse with `pgrep -x pulse`, so it works for Month 3 unchanged.

**A question to think about before the benchmark:** for one quick `/hello`, what does each version do?

| | The extra work per request (besides read + parse + write) |
|---|---|
| Month 1 | nothing: accept, read, write, close, all in one blocking thread |
| Month 2 | **creates and destroys a thread** (Month 2 Week 4: why it was slower than Month 1) |
| Month 3 | a `poll()` round or two, `fcntl` to set non-blocking, the `map` insert/erase, and rebuilding the `pollfd` list |

So where will Month 3 land: near Month 1, near Month 2, or below both? **Write your guess first.** And because `ab` may hit 99% again, also think about how you'd know whether the number is Pulse's limit or `ab`'s.

<details>
<summary>▶ What about wrk? (optional)</summary>

`wrk` is a load generator that runs **several threads** and keeps connections busy. It can produce far more load than `ab`. It isn't installed here (`which wrk` finds nothing). Note that Pulse closes the connection after every request (`Connection: close`, no keep-alive, spec section 13), so `wrk` would open a new connection for every request, like `ab` does. If you want to try it: `sudo apt install wrk`, then `wrk -t4 -c100 -d10s http://localhost:8080/hello`. It's optional. The spec says "evaluate if available".

</details>

---

# Part 7 — Month 1 vs Month 2 vs Month 3

This is the spec's report table. The rows we've measured are filled in, and the rest is this week's work:

| Metric | Month 1 | Month 2 | Month 3 (`poll`) |
|---|---|---|---|
| Architecture | 1 thread, blocking | thread per connection | 1 thread, `poll()` event loop |
| Threads | 1 | 1 + 1 per client (2,001 at 2,000) | **1** |
| File descriptors | 1 per client (one at a time) | 1 per client | **1 per client** (same!) |
| Per-connection thread stack | no | yes (8 MB reserved, ~11 KB used) | **no** |
| Silent client | **freezes everyone** (curl timed out) | isolated by its own thread | ignored by `poll()` until it sends something |
| Idle CPU | 0% | 0% | **0%** (Week 2's busy loop: 99.7%) |
| Where a client's progress lives | local variables | the worker's stack | an explicit `Connection` |
| Memory per idle client (whole system) | – | ~48 KB | **~7 KB** |
| Slow handler (`/slow` sleeping) | everyone waits | only its client waits | **everyone waits** (so it doesn't sleep) |
| Throughput (`/hello`) | ~14,000 req/s (Month 2 Wk 4, another day) | ~8,500 req/s (Month 2 Wk 4, another day) | **measure, all three again** |
| p50 / p99 latency | measure | measure | measure |
| Responsiveness with 2,000 idle clients connected | – | measure | measure |

Month 3's win is **not** "faster". It's **"not stuck, and cheap per connection"**. Whether it's also fast is what Experiment C finds out.

---

# Part 8 — What we'll build this week

Small, on purpose. The spec says Week 4 is *"primarily about understanding, testing and documentation."*

| What | Where | Why |
|---|---|---|
| **Fix the EMFILE trap** | `run_poll_loop()` / `accept_new_clients()` | pause the door while `accept()` fails, and resume when an fd frees up (Part 5c) |
| **Disconnect + malformed tests** | a new test script in `Month3/Week4/` | client vanishes before, during, and after its request, including mid-`/big`; garbage requests; a too-large request. Pass = correct answer or clean close, no fd leak, others unaffected |
| **Tiny `select()` experiment** | `Month3/Week4/select_experiment.cpp` (standalone) | watch a few sockets with `select()`; print the bitmaps before and after; then try an fd ≥ 1024 and watch it break (Part 2) |
| **Benchmark** | reuse `Month2/Week4/bench.sh` | Month 1 vs 2 vs 3, one sitting |
| **README + architecture** | `README.md` | Month 3 = Done; the comparison table; the diagram; known limits (no idle timeout, one thread runs all handlers) |

**Not** this week: `epoll`, timeouts, keep-alive, a full `select()` server, threads in the loop.

---

# Part 9 — The experiments this week

Full commands, predictions and results will go in **notes.html**, as before.

| Experiment | What we'll do | The Pulse question |
|---|---|---|
| **A — Idle connection scaling** | `hold_connections.py` at 100 / 500 / 1,000 / 2,000, Month 2 vs Month 3 (re-confirm Week 3 B, for the final report) | Threads, fds, RSS, CPU per client. Do fds really not disappear? |
| **B — Responsiveness under idle load** | hold 2,000 silent clients, then time many `/hello`s; compare with 0 idle clients | Does `poll()`'s "scan everything" (Part 4) make each request slower when 2,000 others are connected? Month 2 vs Month 3 |
| **C — Throughput** | `bench.sh` on Month 1, 2, 3, same sitting, `ab` CPU visible | req/s, p50, p99. Where does Month 3 land, and is it Pulse's limit or `ab`'s? |
| **D — Descriptor behavior** | `ss -ltnp`, `ls /proc/<pid>/fd \| wc -l`, `ps -T`; then the **EMFILE trap** with `ulimit -n 64`, before and after the fix; then the disconnect / malformed tests | Threads constant? fds back to baseline? Does running out of fds still busy-loop? |
| **E — `select()` vs `poll()`** | the tiny `select_experiment.cpp` | What does each one need from you per call? What happens at fd 1,024? |

The two headline questions: **Is Month 3 faster than Month 2?** And **does running out of fds send Pulse back to 100% CPU?**

---

# Part 10 — Concept check

Try answering these in your own words. They're this week's success criteria, plus the cracks:

1. What does `select()` do? What are `fd_set`, `FD_SET` and `FD_ISSET`?
2. How is it different from `poll()`? Name two things `select()` destroys on every call.
3. Why would a `select()` version of Pulse break during Week 3's Experiment B? (Hint: fd 2004.)
4. Why are both `select()` and `poll()` called *readiness* notification? What do they **not** tell you?
5. With 2,000 idle clients and one active one, what work does each `poll()` round do? Why is that the reason to learn `epoll` next?
6. Why doesn't non-blocking I/O mean zero memory or zero fds per connection? (Week 3 Exp B: 2,005 fds, ~7 KB each.)
7. Pulse runs out of fds and a new client connects. Walk through what happens in `run_poll_loop()`. Why does the CPU go to 100%, and what's the fix? What other trap does this remind you of?
8. A client disconnects while Pulse is writing it 16 MB. What does `write()` return, what would kill the server if we hadn't handled it, and where is that handled?
9. Before the benchmark: will Month 3 beat Month 2 on `/hello` req/s? Why might it, and why might `ab` hide the answer?
