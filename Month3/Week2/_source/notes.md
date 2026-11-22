---
title: "Pulse — Month 3, Week 2: Experiments & Results"
---

<style>
details { background:#fafafa; border:1px solid #ddd; border-radius:6px; padding:0.3em 1.2em 1em; margin:1.2em 0; }
summary { cursor:pointer; font-weight:600; padding:0.6em 0; }
.key { background:#fff8e1; border-left:4px solid #f0c040; padding:0.8em 1.2em; margin:1.2em 0; }
</style>

# What we built this week

**The goal (Month 3):** one thread serves all clients. **Week 1:** `read()` must never get stuck, which `O_NONBLOCK` gives us. **Week 2:** when the thread walks away from a half-finished client, its progress must be written down. That's the **`Connection`** object.

New code (Month 2's `TcpServer` is untouched):

| File | What it is |
|---|---|
| [include/connection.hpp](../../include/connection.hpp) | the `Connection` struct (socket, `input_buffer`, `output_buffer`, `bytes_written`, `state`) and the 3 states: `Reading`, `Writing`, `Closed` |
| [include/event_loop_server.hpp](../../include/event_loop_server.hpp), [src/event_loop_server.cpp](../../src/event_loop_server.cpp) | the one-thread server: non-blocking listening socket, the loop, `handle_read()`, `handle_write()`, cleanup |
| [src/main.cpp](../../src/main.cpp) | new optional `loop` argument, plus a new `GET /big` route (16 MiB, for Experiment D) |
| `Month3/Week2/multi_clients.py` | test client for Experiment C |
| `Month3/Week2/slow_reader.py` | test client for Experiment D |

**Two servers, one binary:**

| Command | Which server |
|---|---|
| `./build/pulse 8080` | **Month 2**: one thread per connection (unchanged) |
| `./build/pulse 8080 loop` | **Month 3, Week 2**: one thread, a `Connection` per client |

---

# How to run the tests

### Build (in WSL, from the Pulse folder)

```bash
cmake -S . -B build && cmake --build build
```

### Terminals

- **T1** runs Pulse. Its log shows every step of every connection: watch it.
- **T2** is the client (`curl`, `nc`, or a Python script).
- **T3** is for looking at Pulse from outside (`ps`, `top`). Get Pulse's PID with `pgrep pulse`.

### How to read the log (loop mode)

Every line starts with **`[fd N]`**, the connection's file descriptor, so you can follow one client through its states:

```
[fd 5] Client connected: 127.0.0.1:58886 -> state Reading (2 open connection(s), still 1 thread)
[fd 5] read 8 bytes -> input_buffer now 8 bytes
[fd 5] parser: Incomplete -> stay in Reading (the 8 bytes wait in input_buffer while the thread serves others)
[fd 5] read 32 bytes -> input_buffer now 40 bytes
[fd 5] parser: Complete (40 bytes): GET /hello HTTP/1.1
[fd 5] -> state Writing (200, 101 bytes to send)
[fd 5] -> state Closed (response fully sent)
```

That's the state machine from Part 3 of the concepts doc, `Reading → Writing → Closed`, printed live.

<div class="key">
<b>Expected and fine this week:</b> in loop mode Pulse uses <b>~100% of one CPU core even with no clients at all</b>. The loop visits every connection non-stop (busy polling, Week 1 Experiment B). <code>poll()</code> fixes this in Week 3.
</div>

**Write your predictions in `Month3/Week2/notes.txt` before each experiment.**

---

# Experiment A — Silent client

### Why we run this

This is the problem the whole of Month 3 exists for. Month 1: one silent client froze everyone. Month 2: fixed, but by spending a whole thread on the silent client. **Can one thread now serve `curl` while a silent client is connected?** If yes, Week 1 + Week 2 together work.

### How

Run it twice: first Month 2, then Month 3. Stop Pulse with Ctrl+C between runs.

```bash
./build/pulse 8080          # T1  (first run: Month 2)
./build/pulse 8080 loop     # T1  (second run: Month 3)

nc localhost 8080           # T2  connect and type NOTHING. Leave it open.

curl -s localhost:8080/hello -w "\n%{time_total} s\n"    # T3  the second client
ps -o nlwp= -p $(pgrep pulse)                            # T3  number of threads
top -p $(pgrep pulse)                                    # T3  CPU (press q to quit)
```

When done, Ctrl+C the `nc`.

### What to look at

- Does `curl` get `Hello from Pulse!`, and how fast?
- Number of threads, Month 2 vs Month 3, while `nc` is connected.
- In the loop-mode log: what does the `nc` connection's line say, and what state is it in?
- CPU: Month 2 vs Month 3.

### What we saw

While `nc` was connected and silent:

| | Month 2 (`./build/pulse 8080`) | Month 3 (`./build/pulse 8080 loop`) |
|---|---|---|
| `curl /hello` answered? | **yes**, in 4.5 ms | **yes**, in 1.9 ms |
| Threads | **2** (main + one worker stuck on `nc`) | **1** (everyone shares it) |
| CPU (`top %CPU`) | **0%** | **100%** |
| State (`top S` column) | `S` (asleep) | `R` (running) |
| Reserved memory (`top VIRT`) | 88,980 KB | 7,052 KB |
| Real memory (`top RES`) | 4,096 KB | 3,840 KB |
| When `nc` was closed (Ctrl+C) | `[TID 1016] Client disconnected before completing a request (0 bytes)` | `[fd 4] -> state Closed (client closed before completing a request)` |

### What it means

- **Both servers passed the test.** The silent client didn't block `curl` in either one. Month 1 would have failed here: its only thread would have been stuck in `read()` on `nc`.
- **But they pass in different ways.** Month 2 spent a **whole extra thread** on the silent client: thread count 2, and that worker sat asleep in `read()` doing nothing. Month 3 used **no extra thread**. The `nc` client was just a `Connection` (`fd 4`) sitting in `Reading`, and every visit to it got `EAGAIN` and moved on.
- **You can see the thread's cost in `VIRT`:** 89 MB vs 7 MB. Most of that difference is the worker thread's **8 MB stack reservation** (plus a memory area the C library sets up for each extra thread), the "reserved" memory from Month 2 Week 4. Real memory (`RES`) barely differs with only one silent client. With thousands of them it adds up: about 49 KB each.
- **Month 3's price: 100% CPU while nothing is happening.** `R` and 100%: the loop visits `fd 4` non-stop, getting `EAGAIN` hundreds of thousands of times a second. That's busy polling, exactly Week 1 Experiment B. Month 2 was at 0%, because its threads sleep inside the kernel. This is the one thing Week 3's `poll()` fixes.
- **The log shows the state machine.** `fd 5` (curl) went `Reading → Writing → Closed` in one visit. `fd 4` (`nc`) stayed in `Reading` the whole time, then went to `Closed` when `read()` returned 0.
- **The two `curl` times (4.5 vs 1.9 ms) are both "instant".** One request each isn't enough to say which server is faster. That's a Week 4 benchmark question.

**Your predictions:** none were written in notes.txt for A. Please fill in B–E before running them.

<details>
<summary>▶ Raw output (optional)</summary>

```
=== Month 2: ./build/pulse 8080
Pulse listening on port 8080... (stats mode: mutex)
Client connected: 127.0.0.1:42806                     <- nc
Client connected: 127.0.0.1:39286                     <- curl
[TID 1023] Parsed (83 bytes total): GET /hello HTTP/1.1
[TID 1016] Client disconnected before completing a request (0 bytes received so far).

$ curl -s localhost:8080/hello -w "\n%{time_total} s\n"
Hello from Pulse!
0.004456 s
$ ps -o nlwp= -p $(pgrep pulse)
   2
top:   PID   VIRT    RES    SHR S  %CPU
      1005  88980   4096   3968 S   0.0

=== Month 3: ./build/pulse 8080 loop
Pulse listening on port 8080... (MONTH 3 event loop: ONE thread, non-blocking sockets, stats mode: mutex)
[fd 4] Client connected: 127.0.0.1:38386 -> state Reading (1 open connection(s), still 1 thread)
[fd 5] Client connected: 127.0.0.1:44040 -> state Reading (2 open connection(s), still 1 thread)
[fd 5] read 83 bytes -> input_buffer now 83 bytes
[fd 5] parser: Complete (83 bytes): GET /hello HTTP/1.1
[fd 5] -> state Writing (200, 101 bytes to send)
[fd 5] -> state Closed (response fully sent)
[fd 4] -> state Closed (client closed before completing a request)

$ curl -s localhost:8080/hello -w "\n%{time_total} s\n"
Hello from Pulse!
0.001866 s
$ ps -o nlwp= -p $(pgrep pulse)
   1
top:   PID   VIRT    RES    SHR S  %CPU
      1096   7052   3840   3712 R 100.0
```
</details>

---

# Experiment B — Fragmented request

### Why we run this

A request can arrive in pieces (`"GET /hel"` … `"lo HTTP/1.1..."`). In Month 2 the thread **waited** between the pieces, and `raw_request` stayed alive on its stack. Now the thread **leaves** between the pieces. **Does `input_buffer` keep `"GET /hel"` safe until the rest arrives?**

### How

```bash
./build/pulse 8080 loop      # T1

# T2: send "GET /hel", wait 3 s, send the rest
(printf 'GET /hel'; sleep 3; printf 'lo HTTP/1.1\r\nHost: localhost\r\n\r\n'; sleep 1) | nc localhost 8080
```

Bonus, during those 3 seconds, in T3: `curl -s localhost:8080/health`. Is it answered straight away, while the half request is waiting?

### What to look at

- The log lines for that `[fd N]`: how many `read` lines, what the parser says after each one, and `input_buffer`'s size.
- Does the client finally get `Hello from Pulse!`?
- Is the bonus `curl` answered immediately, or only after the 3 seconds?

### What we saw

The client was `fd 4`:

| Moment | What arrived | `input_buffer` | Parser says | State |
|---|---|---|---|---|
| 0 s | `"GET /hel"` | **8 bytes** | `Incomplete` | stays in **Reading** |
| (3 s of nothing) | — | still 8 bytes | — | still Reading |
| 3 s | `"lo HTTP/1.1\r\nHost: localhost\r\n\r\n"` | 8 + 32 = **40 bytes** | `Complete`: `GET /hello` | **Writing**, then **Closed** |

The client got `HTTP/1.1 200 OK … Hello from Pulse!`. (The bonus `curl /health` during the 3 seconds wasn't run.)

### What it means

- **The first piece survived the wait.** After `"GET /hel"` the parser said `Incomplete`, and the 8 bytes stayed in `fd 4`'s `input_buffer` for 3 seconds. When the rest arrived it was **appended** (8 → 40 bytes), and the same unchanged parser now saw a complete `GET /hello`.
- **This time the thread didn't wait in between.** Month 2's worker would have sat inside `read()` for those 3 seconds, with `raw_request` on its stack. Here the one thread left `fd 4` after the first piece. The bytes were kept in the `Connection`, not on a stack, so they weren't lost. That's the whole idea of Week 2 in one test.
- **One `read()` is still not one request.** Two `read`s made one request: the Month 1 Week 3 lesson, now handled without waiting.
- **The state machine did exactly what Part 3 of the concepts doc drew:** `Reading` (Incomplete, stay) → `Reading` (Complete) → `Writing` → `Closed`.
- **Not proven yet:** that *other* clients were served during those 3 seconds. That was the bonus `curl`. Experiment C tests it properly, with 9 clients at once.

<details>
<summary>▶ Raw output (optional)</summary>

```
=== T1: ./build/pulse 8080 loop
[fd 4] Client connected: 127.0.0.1:59820 -> state Reading (1 open connection(s), still 1 thread)
[fd 4] read 8 bytes -> input_buffer now 8 bytes
[fd 4] parser: Incomplete -> stay in Reading (the 8 bytes wait in input_buffer while the thread serves others)
[fd 4] read 32 bytes -> input_buffer now 40 bytes
[fd 4] parser: Complete (40 bytes): GET /hello HTTP/1.1
[fd 4] -> state Writing (200, 101 bytes to send)
[fd 4] -> state Closed (response fully sent)

=== T2
$ (printf 'GET /hel'; sleep 3; printf 'lo HTTP/1.1\r\nHost: localhost\r\n\r\n'; sleep 1) | nc localhost 8080
HTTP/1.1 200 OK
Content-Type: text/plain
Content-Length: 17
Connection: close

Hello from Pulse!
```
</details>

---

# Experiment C — Many clients, each at a different stage

### Why we run this

One thread now juggles **many** half-finished clients at once. The danger: mixing them up, e.g. one client's bytes landing in another client's buffer. **Does every `Connection` keep its own progress?**

The script opens 9 connections at once:

| Group | What it sends | Expected answer |
|---|---|---|
| 3 **silent** | nothing… until the very end, then `GET /stats` | the stats text |
| 3 **half** | `"GET /hea"`, then 2 s later `"lth HTTP/1.1..."` | `OK` (from `/health`) |
| 3 **complete** | a full `GET /hello` straight away | `Hello from Pulse!` |

Each group asks for a **different path** on purpose: if the server mixed two clients up, someone would get the wrong body, a 400 or a 404, and the script prints **FAIL**.

### How

```bash
./build/pulse 8080 loop                            # T1
python3 Month3/Week2/multi_clients.py              # T2
```

While it runs (it takes about 4 s), in T3: `ps -o nlwp= -p $(pgrep pulse)`.

### What to look at

- The script's last line: `RESULT: _ / 9`.
- STEP 1: are the complete clients answered while the silent and half ones are still open?
- In the log: the half clients' `input_buffer` sizes, 8 bytes and then 41.
- Thread count while 9 clients are connected.

### What we saw

| Group | What they sent | When answered | Answer | Result |
|---|---|---|---|---|
| 3 **complete** | full `GET /hello` straight away | **0.07 s**, while the other 6 were still hanging | `Hello from Pulse!` | 3 PASS |
| 3 **half** | `"GET /hea"`, then 2 s later `"lth HTTP/1.1..."` | 2.07 s, right after the second piece | `OK` (from `/health`) | 3 PASS |
| 3 **silent** | nothing for 4 s, then `GET /stats` | 4.07 s, right after they sent | `stats_mode: mutex …` | 3 PASS |

**RESULT: 9 / 9 clients got the right response.** (The Pulse log and the thread count weren't captured this run. Experiment A already showed 1 thread in loop mode.)

### What it means

- **Nobody waited for anybody.** The 3 complete clients were answered at 0.07 s, while 6 other connections were open and unfinished (3 silent, 3 half). With one thread, that only works because the thread never waits on any one client: every visit to a silent or half client gets `EAGAIN` and moves on.
- **Every client kept its own progress.** For 2 seconds, three different `Connection`s each held `"GET /hea"` in their own `input_buffer`. When `"lth ..."` arrived, each was added to the right buffer, and all three became `GET /health`. If any bytes had landed in the wrong buffer, a client would have got the wrong body, a 400 or a 404, and the script would have printed FAIL.
- **Different paths per group proved there was no mixing.** Complete clients asked for `/hello`, half ones for `/health`, silent ones for `/stats`, and every client got the body for its own path.
- **Silent clients cost nothing but waiting.** They sat in `Reading` for 4 seconds, and the moment they finally sent `GET /stats` they were answered. Their `Connection` had kept them alive and ready the whole time.
- **This is the "order slip" working at scale:** 9 tables, one waiter, each slip remembering its own table's order.

<details>
<summary>▶ Raw output (optional)</summary>

```
$ python3 Month3/Week2/multi_clients.py
[  0.07 s] opened 9 connections: 3 silent, 3 half, 3 complete
[  0.07 s] half clients sent "GET /hea"; complete clients sent a full GET /hello
[  0.07 s] STEP 1: reading the 3 complete clients (silent + half are still hanging):
[  0.07 s]   complete #1 -> HTTP/1.1 200 OK  body: 'Hello from Pulse!'    PASS
[  0.07 s]   complete #2 -> HTTP/1.1 200 OK  body: 'Hello from Pulse!'    PASS
[  0.07 s]   complete #3 -> HTTP/1.1 200 OK  body: 'Hello from Pulse!'    PASS
[  2.07 s] STEP 2: half clients now send the rest: "lth HTTP/1.1 ..." (-> GET /health)
[  2.07 s]   half #1     -> HTTP/1.1 200 OK  body: 'OK'                   PASS
[  2.07 s]   half #2     -> HTTP/1.1 200 OK  body: 'OK'                   PASS
[  2.07 s]   half #3     -> HTTP/1.1 200 OK  body: 'OK'                   PASS
[  4.07 s] STEP 3: silent clients finally send GET /stats:
[  4.07 s]   silent #1   -> HTTP/1.1 200 OK  body: 'stats_mode: mutex'    PASS
[  4.07 s]   silent #2   -> HTTP/1.1 200 OK  body: 'stats_mode: mutex'    PASS
[  4.07 s]   silent #3   -> HTTP/1.1 200 OK  body: 'stats_mode: mutex'    PASS
[  4.07 s] RESULT: 9 / 9 clients got the right response
```
</details>

---

# Experiment D — Partial writes

### Why we run this

`write()` only copies bytes into the kernel's send buffer, and that buffer has a limit. If the response is big and the client isn't reading, `write()` takes only **part** of it, and then returns `EAGAIN`. Month 2's `write_all()` simply **waited**. With one thread we can't wait, so `bytes_written` has to remember where we stopped. **Does it, and does the thread keep serving others meanwhile?**

A normal response (~100 bytes) never causes this, so we force it: `GET /big` is a **16 MiB** response, and the client **doesn't read it** for 5 seconds.

### How

```bash
./build/pulse 8080 loop                           # T1
python3 Month3/Week2/slow_reader.py               # T2
```

The script:

1. asks for `/big` and doesn't read;
2. 1 s later, sends a normal `GET /hello` on a second connection and times it;
3. after 5 s, reads all of `/big` and checks every byte arrived.

### What to look at

- The log: the `partial write` line (how much did the first `write()` take?), then `EAGAIN: send buffer full`, then `send buffer has room again`, and how `bytes_written` grows to 16777306.
- The script: how long did the second client's `/hello` take while `/big` was stuck?
- The last line: `PASS: every byte arrived`?

### What we saw

`fd 4` asked for `/big`: 16,777,306 bytes to send (16 MiB body + 90 bytes of headers).

| Moment | What happened | `bytes_written` |
|---|---|---|
| right away | first `write()` took **2.6 MB** of the 16.8 MB offered (a **partial write**) | 2.6 MB |
| next try | `write()` → **`EAGAIN`**: send buffer full. Stays in **Writing** | 2.6 MB |
| 0–5 s (client not reading) | a few small trickles of ~47 KB each, `EAGAIN` again after every one | 2.6 → 2.9 MB |
| **1 s** | **`fd 5` (`GET /hello`) connected, was answered and closed**: in **0.8 ms**, right in the middle of `fd 4`'s stall | (`fd 4` untouched) |
| 5 s (client starts reading) | big writes: 4.1 MB, 7.5 MB, 1.0 MB, 1.3 MB | → **16,777,306 / 16,777,306** |
| end | `fd 4 -> state Closed (response fully sent)` | done |

Script: `PASS: every byte arrived`, all 16,777,216 body bytes.

### What it means

- **`write()` really does send only part of the response.** The first call took 2.6 MB out of 16.8 MB. That's roughly how much the kernel could hold for this connection: Pulse's send buffer plus the client's receive buffer. The rest physically had nowhere to go until the client read something.
- **`EAGAIN` on `write()` means the same as on `read()`: "not now".** The send buffer was full. Month 2's `write_all()` would have **waited** here, and with one thread, so would every other client. Instead `fd 4` stayed in `Writing`, and `bytes_written` (2,625,600) recorded exactly where to resume.
- **Other clients weren't affected at all.** `fd 5`'s `/hello` was answered in **0.8 ms**, in the middle of `fd 4`'s stall. In the log, `fd 5`'s whole life (connect → read → Complete → Writing → Closed) sits *between* two `fd 4` stall lines. That is one thread serving two clients, one of them stuck.
- **Resuming from `bytes_written` lost nothing.** Every later `write()` started at `output_buffer + bytes_written`, and the client received **every single byte**. If the offset were wrong, bytes would have been sent twice or skipped, and the PASS check would have failed.
- **Why the small 47 KB trickles while the client wasn't reading?** The kernel slowly gives the connection a bit more buffer space (TCP grows its buffers on its own). It isn't the client reading. The real flood only came at 5 s, when the client actually read: writes of 4 to 7 MB at once.
- **This is why we forced it with 16 MiB and a non-reading client.** A normal 100-byte `/hello` fits in one `write()` every time. Partial writes only show up when the response is big *and* the client is slow.

<details>
<summary>▶ Raw output (optional)</summary>

```
=== T2: python3 Month3/Week2/slow_reader.py
[  0.06 s] sent GET /big (16777216 byte body). NOT reading it for 5.0 s ...
[  1.06 s] meanwhile, a second client's GET /hello answered in 0.8 ms: 'Hello from Pulse!'
[  5.06 s] now reading the whole /big response ...
[  5.24 s] received 16777306 bytes total: status 'HTTP/1.1 200 OK', body 16777216 bytes -> PASS: every byte arrived

=== T1: ./build/pulse 8080 loop
[fd 4] Client connected: 127.0.0.1:53974 -> state Reading (1 open connection(s), still 1 thread)
[fd 4] read 38 bytes -> input_buffer now 38 bytes
[fd 4] parser: Complete (38 bytes): GET /big HTTP/1.1
[fd 4] -> state Writing (200, 16777306 bytes to send)
[fd 4] partial write: write() took 2625600 of 16777306 bytes offered -> bytes_written 2625600 / 16777306
[fd 4] write() -> EAGAIN: send buffer full. Stay in Writing, serve others, resume later (14151706 bytes still to send)
[fd 4] send buffer has room again: write() took 47424 of 14151706 bytes offered -> bytes_written 2673024 / 16777306
[fd 4] write() -> EAGAIN: send buffer full. Stay in Writing, serve others, resume later (14104282 bytes still to send)
[fd 4] send buffer has room again: write() took 47424 of 14104282 bytes offered -> bytes_written 2720448 / 16777306
[fd 4] write() -> EAGAIN: send buffer full. Stay in Writing, serve others, resume later (14056858 bytes still to send)
[fd 5] Client connected: 127.0.0.1:53990 -> state Reading (2 open connection(s), still 1 thread)
[fd 5] read 40 bytes -> input_buffer now 40 bytes
[fd 5] parser: Complete (40 bytes): GET /hello HTTP/1.1
[fd 5] -> state Writing (200, 101 bytes to send)
[fd 5] -> state Closed (response fully sent)
[fd 4] send buffer has room again: write() took 94848 of 14056858 bytes offered -> bytes_written 2815296 / 16777306
[fd 4] write() -> EAGAIN: send buffer full. Stay in Writing, serve others, resume later (13962010 bytes still to send)
[fd 4] send buffer has room again: write() took 47424 of 13962010 bytes offered -> bytes_written 2862720 / 16777306
[fd 4] partial write: write() took 4143488 of 13914586 bytes offered -> bytes_written 7006208 / 16777306
[fd 4] partial write: write() took 7465062 of 9771098 bytes offered -> bytes_written 14471270 / 16777306
[fd 4] write() -> EAGAIN: send buffer full. Stay in Writing, serve others, resume later (2306036 bytes still to send)
[fd 4] send buffer has room again: write() took 1047728 of 2306036 bytes offered -> bytes_written 15518998 / 16777306
[fd 4] write() -> EAGAIN: send buffer full. Stay in Writing, serve others, resume later (1258308 bytes still to send)
[fd 4] send buffer has room again: write() took 1258308 of 1258308 bytes offered -> bytes_written 16777306 / 16777306
[fd 4] -> state Closed (response fully sent)
```
</details>

---

# Experiment E — The `/slow` trap

### Why we run this

Non-blocking sockets stop the thread waiting **in `read()` and `write()`**. But `GET /slow`'s handler calls `sleep(5)`, which is waiting **in our own code**. With one thread for everyone, what happens to the other clients? (Concepts doc, Part 6.)

### How

Run it in both modes:

```bash
./build/pulse 8080          # T1  (Month 2)
./build/pulse 8080 loop     # T1  (Month 3)

curl -s localhost:8080/slow &                               # T2: start /slow in the background
curl -s localhost:8080/hello -w "\n%{time_total} s\n"       # T2: right after it
```

### What to look at

- How long `/hello` takes in Month 2 vs Month 3.
- In the loop-mode log: when does the `/hello` connection even get **accepted**?

### What we saw

`/slow` was sent first, and `/hello` 0.2 s later. *(Month 2: your run. Month 3: run by Claude, after your loop run went without the `/slow` request.)*

| | Month 2 (`./build/pulse 8080`) | Month 3 (`./build/pulse 8080 loop`) |
|---|---|---|
| `/hello` took | **0.0015 s** (instant) | **4.79 s** |
| Threads during `/slow` | 2 (main + the `/slow` worker; a third for `/hello` briefly) | **1** |
| What Pulse's thread was doing (`ps` STAT / WCHAN) | — | `S` / **`hrtimer_nanosleep`**: the ONE thread asleep inside `/slow`'s `sleep()` |
| When `/hello` was accepted | straight away, own thread (TID 565) | only **after `/slow` was fully sent and closed** |

Month 3's log, in order: `fd 4` = `/slow` (Complete → Writing → Closed), and **only then** the `/hello` client connected (and got `fd 4` again, because the number had just been freed).

### What it means

- **One sleeping handler froze the whole Month 3 server for 5 seconds.** `/slow` calls `sleep(5)` *on the only thread*. While it sleeps, the thread isn't going round the loop, so no `accept()`, no reads, no writes. `/hello` sat in the kernel's waiting queue at the door, untouched. Its 4.79 s is just the rest of `/slow`'s 5 s sleep.
- **Month 2 didn't care,** because `/slow` slept on its own worker thread, and `/hello` got a fresh thread and was answered in 1.5 ms. That's the one thing thread-per-connection does better.
- **Non-blocking sockets didn't help, because the waiting wasn't in a socket.** `O_NONBLOCK` stops waiting in `read()`, `write()` and `accept()`. `sleep()` is *our own code* waiting. `ps` showed it: `hrtimer_nanosleep`, the same as Week 1's "patient" mode, not a socket wait.
- **Funny side effect: CPU dropped to ~0% during those 5 s.** The busy loop only spins when it's going round. Asleep in `sleep()`, it couldn't spin, or serve anybody.
- **The rule for event loops:** every handler must be **quick**. Anything slow (a `sleep`, a heavy computation, a slow database call) freezes every client. Real servers send slow work to separate worker threads, which is **Month 5**. For Week 3, `/slow` must not sleep inside the event loop (Month 3 spec, Week 3).

<details>
<summary>▶ Raw output (optional)</summary>

```
=== Month 2 (your run)
Client connected: 127.0.0.1:55438
[TID 11408] Parsed (82 bytes total): GET /slow HTTP/1.1
Client connected: 127.0.0.1:55446
[TID 11409] Parsed (83 bytes total): GET /hello HTTP/1.1
$ curl -s localhost:8080/hello -w "\n%{time_total} s\n"
Hello from Pulse!
0.001498 s

=== Month 3 (Claude's run)
pulse 0.7 s in: threads=   1  stat/wchan: S+   hrtimer_nanosleep
Hello from Pulse!
/hello took 4.788808 s
Slow response from Pulse (slept 5 s)  [/slow took 5.001151 s]

Pulse listening on port 8080... (MONTH 3 event loop: ONE thread, non-blocking sockets, stats mode: mutex)
[fd 4] Client connected: 127.0.0.1:41582 -> state Reading (1 open connection(s), still 1 thread)
[fd 4] read 82 bytes -> input_buffer now 82 bytes
[fd 4] parser: Complete (82 bytes): GET /slow HTTP/1.1
[fd 4] -> state Writing (200, 120 bytes to send)
[fd 4] -> state Closed (response fully sent)
[fd 4] Client connected: 127.0.0.1:41592 -> state Reading (1 open connection(s), still 1 thread)
[fd 4] read 83 bytes -> input_buffer now 83 bytes
[fd 4] parser: Complete (83 bytes): GET /hello HTTP/1.1
[fd 4] -> state Writing (200, 101 bytes to send)
[fd 4] -> state Closed (response fully sent)
```
</details>

---

# Week 2 summary

**The goal:** one thread serves all clients. **Week 2's job:** when that thread walks away from a half-finished client, remember where the client was. That's the `Connection` object.

| Experiment | Question | Answer |
|---|---|---|
| **A** silent client | Can one thread serve `curl` while a client sits silent? | **Yes.** 1 thread (Month 2 needed 2). Price: 100% CPU from the busy loop |
| **B** fragmented request | Does `"GET /hel"` survive while the thread is away? | **Yes.** 8 bytes stayed in `input_buffer`, then 40 bytes made `GET /hello` |
| **C** 9 clients at once | Does each `Connection` keep its own progress? | **Yes, 9 / 9.** Complete ones answered while the others were still hanging |
| **D** partial writes | Does `bytes_written` remember the unsent part? | **Yes.** The first write sent 2.6 of 16.8 MB, then `EAGAIN`; every byte arrived, and another client was served in 0.8 ms meanwhile |
| **E** `/slow` | Can one slow handler hurt everyone? | **Yes.** `/hello` waited 4.8 s (Month 2: 1.5 ms). Handlers must be quick |

**What we now have:**

1. **One thread, many clients.** Silent, half-finished and stuck clients don't block anyone, because each one's progress lives in its own `Connection` (`input_buffer`, `output_buffer`, `bytes_written`, `state`).
2. **The parser, router and handlers didn't change.** Only the loop around them did.

**What's still wrong (the next steps):**

1. **100% CPU when idle.** The loop asks every socket non-stop. **Week 3: `poll()`**, the kernel tells us which sockets are ready, and the thread sleeps until then.
2. **A slow handler freezes everyone** (Experiment E). For Week 3, keep handlers quick. The real fix is worker threads, in **Month 5**.
