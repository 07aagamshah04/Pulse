---
title: "Pulse — Month 3, Week 3: Experiments & Results"
---

<style>
details { background:#fafafa; border:1px solid #ddd; border-radius:6px; padding:0.3em 1.2em 1em; margin:1.2em 0; }
summary { cursor:pointer; font-weight:600; padding:0.6em 0; }
.key { background:#fff8e1; border-left:4px solid #f0c040; padding:0.8em 1.2em; margin:1.2em 0; }
</style>

# What we built this week

**The goal (Month 3):** one thread serves all clients. **Week 1:** `read()` never gets stuck. **Week 2:** each client's progress lives in a `Connection`. **Week 3:** stop asking every socket non-stop. **`poll()`** sleeps until the kernel says which sockets are ready, then we visit only those.

| File | What changed |
|---|---|
| [src/event_loop_server.cpp](../../src/event_loop_server.cpp) | new **`run_poll_loop()`**: build the `pollfd` list (door → `POLLIN`, each `Connection` → `POLLIN` or `POLLOUT` by state), `poll()`, visit only the ready ones. Week 2's loop kept as `run_busy_loop()`. `handle_read()` / `handle_write()` **unchanged** |
| [include/event_loop_server.hpp](../../include/event_loop_server.hpp) | `LoopMode::Poll` / `LoopMode::Busy` |
| [src/main.cpp](../../src/main.cpp) | new `busy` option; in event-loop modes `/slow` **no longer sleeps** (it would freeze everyone, Week 2 Exp E) |
| `Month2/Week4/hold_connections.py` | one new line: **Pulse's CPU %** while the connections are idle |
| `Month3/Week3/slow_senders.py` | test client for Experiment C |
| `Month3/Week3/mixed_workload.py` | test client for Experiment D |

**Three servers, one binary:**

| Command | Which server |
|---|---|
| `./build/pulse 8080` | **Month 2**: one thread per connection |
| `./build/pulse 8080 busy` | **Month 3, Week 2**: one thread, busy loop (~100% CPU when idle) |
| `./build/pulse 8080 loop` | **Month 3, Week 3**: one thread, `poll()` event loop |

---

# How to run the tests

### Build (in WSL, from the Pulse folder)

```bash
cmake -S . -B build && cmake --build build
```

**Month 1** is only needed for Experiment A. Get it back from git into a separate folder, as in Month 2 Week 4:

```bash
git worktree add ../pulse-month1 dc0ce76
cmake -S ../pulse-month1 -B ../pulse-month1/build && cmake --build ../pulse-month1/build
```

(When the week is finished: `git worktree remove ../pulse-month1`.)

### Terminals

- **T1** runs Pulse.
- **T2** is the client.
- **T3** looks at Pulse from outside. `$(pgrep -x pulse)` gives Pulse's PID.

Useful commands in T3:

| Command | Shows |
|---|---|
| `ps -o nlwp=,stat=,wchan:20= -p $(pgrep -x pulse)` | threads, state (`S` asleep / `R` running), and where it's asleep |
| `top -p $(pgrep -x pulse)` | live `%CPU` (press `q` to quit) |

<div class="key">
<b>What to look for all week:</b> in <code>loop</code> mode, an idle Pulse should be <code>S</code> (asleep) in <b><code>do_sys_poll</code></b>, the kernel side of <code>poll()</code>, at about <b>0% CPU</b>. Compare with Week 2's <code>R</code> at 100%.
</div>

**Write your predictions in `Month3/Week3/notes.txt` before each experiment.**

---

# Experiment A — Silent client: Month 1 vs Month 2 vs Month 3

### Why we run this

The problem the whole project has been chasing since Month 1: **one silent client.** Month 1 froze. Month 2 survived by spending a thread. Month 3 Week 2 survived with one thread, but at 100% CPU. **Does Week 3 finally get all of it right: answers `curl`, 1 thread, ~0% CPU?**

### How

Run the same three steps against **four** servers, one at a time (Ctrl+C between them):

```bash
../pulse-month1/build/pulse 8080     # T1, run 1: Month 1
./build/pulse 8080                   # T1, run 2: Month 2
./build/pulse 8080 busy              # T1, run 3: Month 3, Week 2
./build/pulse 8080 loop              # T1, run 4: Month 3, Week 3
```

Each time:

```bash
nc localhost 8080                                              # T2: connect, type NOTHING, leave it open
curl -s -m 5 localhost:8080/hello -w "\n%{time_total} s\n"     # T3: -m 5 = give up after 5 s
ps -o nlwp=,stat=,wchan:20= -p $(pgrep -x pulse)               # T3
top -p $(pgrep -x pulse)                                       # T3: %CPU, then q
```

Then Ctrl+C the `nc`, then Ctrl+C Pulse.

### What to look at

- Does `curl` get `Hello from Pulse!`, or give up after 5 s?
- Threads, state and `WCHAN` for each server.
- `%CPU` for each server.

### What we saw

Same test on all four, run back to back (silent client connected first, then `curl /hello`):

| Server | `curl /hello` | Threads | State / WCHAN | %CPU |
|---|---|---|---|---|
| Month 1 | **gave up after 5.0 s** (no answer) | 1 | `S` `wait_woken` | 0.0 |
| Month 2 | answered in **1.6 ms** | 2 | `S` `inet_csk_accept` | 0.0 |
| Month 3 `busy` (Week 2) | answered in **0.5 ms** | 1 | **`R`** (running) | **99.0** |
| Month 3 `loop` (Week 3) | answered in **0.8 ms** | **1** | `S` **`do_sys_poll`** | **0.0** |

### What it means

- **Month 1 is still stuck.** Its only thread is asleep inside `read()` on the silent client (`wait_woken`), so nobody calls `accept()` for `curl`. `curl` gave up after 5 s.
- **Month 2 answers, but pays a thread.** The silent client has its own thread, asleep in `read()`. The `ps` line shows the main thread, asleep in `accept()` (`inet_csk_accept`). That's 2 threads for 1 silent client.
- **Week 2's busy loop answers with 1 thread, but burns a whole core.** `R` at 99% CPU means it is asking the silent client "anything?" nonstop, even when nobody sends anything.
- **Week 3's loop does all three right: it answers, uses 1 thread, and stays at 0% CPU.** It's asleep in `do_sys_poll`, the kernel side of `poll()`. The kernel woke it only when `curl` connected, and the silent client was never read at all.
- **Pulse code:** this is step 3 of `run_poll_loop()`. The silent client's `revents` stays `0`, so the loop does `continue` and no `read()` happens.

This is the problem we've had since Month 1, and it is now fully solved.

<details>
<summary>Raw output</summary>

```text
================ Month 1 : ./m1/build/pulse 8080
--- curl (silent client connected)

5.002221 s  (exit=28)              <- 28 = curl's "timed out"
--- ps nlwp/stat/wchan
   1 S+   wait_woken
--- top
   1024 aagam  20 0   7324   4224   4096 S   0.0   0.1   0:00.01 pulse
--- log tail
Client connected: 127.0.0.1:56186
Client disconnected before completing a request (0 bytes received so far).
Client connected: 127.0.0.1:56198        <- curl is only accepted AFTER the silent client left
Parsed (83 bytes total): GET /hello HTTP/1.1

================ Month 2 : ./build/pulse 8080
Hello from Pulse!
0.001587 s  (exit=0)
   2 Sl+  inet_csk_accept
    963 aagam  20 0  89260   4224   4096 S   0.0   0.1   0:00.01 pulse

================ Month 3 busy : ./build/pulse 8080 busy
Hello from Pulse!
0.000529 s  (exit=0)
   1 R+   -
    979 aagam  20 0   7332   4096   3968 R  99.0   0.1   0:03.23 pulse

================ Month 3 loop : ./build/pulse 8080 loop
Hello from Pulse!
0.000785 s  (exit=0)
   1 S+   do_sys_poll
    995 aagam  20 0   7332   4224   4096 S   0.0   0.1   0:00.01 pulse
--- log tail
[fd 5] Client connected: 127.0.0.1:55086 -> state Reading (2 open connection(s), still 1 thread)
[fd 5] read 83 bytes -> input_buffer now 83 bytes
[fd 5] parser: Complete (83 bytes): GET /hello HTTP/1.1
[fd 5] -> state Writing (200, 101 bytes to send)
[fd 5] -> state Closed (response fully sent)
[fd 4] -> state Closed (client closed before completing a request)
```

How it was run: one script per server: start Pulse, open a Python socket that sends nothing, `curl -m 5`, `ps`, `top -b -n 2 -d 1` (2nd sample). Month 1 was built from commit `dc0ce76` via `git archive`.

</details>

---

# Experiment B — Many idle connections: Month 2 vs Month 3

### Why we run this

The reason Month 3 exists. Month 2 Week 4 measured **~49 KB of whole-system memory and 1 thread per idle client**, and found that 2,000 idle clients cost ~98 MB. **What does each idle client cost now**: threads, fds, memory, CPU?

### How

Run it twice, Month 2 then Month 3 (`loop`). Send the log to `/dev/null`: thousands of "Client connected" lines would slow the test down (Month 2 Week 2's lesson).

```bash
./build/pulse 8080 > /dev/null 2>&1          # T1, run 1: Month 2
./build/pulse 8080 loop > /dev/null 2>&1     # T1, run 2: Month 3

python3 Month2/Week4/hold_connections.py --port 8080 --counts 100 500 1000 2000    # T2
```

For each count, the script opens that many connections, sends nothing, measures, closes them, and measures again.

Optional third run: the same with `./build/pulse 8080 busy > /dev/null 2>&1`, to see the busy loop's CPU with thousands of clients.

### What to look at

For each count, compare Month 2 and Month 3:

- **threads** (`DURING`)
- **open fds** (`DURING`): one per connection in both?
- **VmRSS per conn**: Month 2's ~49 KB vs now
- **Pulse CPU while idle**: the new last line
- **AFTER**: does everything go back to the BEFORE numbers?

### What we saw

I ran all three servers (Month 2, `loop`, `busy`), back to back. These are the numbers at **2,000 idle clients** (100 / 500 / 1000 show the same pattern, see raw output):

| At 2,000 idle clients | Month 2 | Month 3 `loop` | Month 3 `busy` |
|---|---|---|---|
| threads | **2,001** | **1** | 1 |
| open fds | 2,005 | 2,005 | 2,005 |
| Pulse's own memory (VmRSS) per client | 11.5 KB | **0.1 KB** | 0.1 KB |
| reserved memory (VmSize) | **16.9 GB** (8 MB stack each) | 7.2 MB | 7.3 MB |
| kernel stacks | +32 MB (16 KB each) | +0 | +0 |
| **whole system** memory per client (MemAvailable) | **48.3 KB** | **7.2 KB** | ~5 KB |
| Pulse CPU while all idle | 0.0% | **0.0%** | **99.7%** |
| AFTER: back to BEFORE? | yes | yes | yes |

### What it means

- **Threads: 2,001 vs 1.** Month 2 makes one thread per client. Month 3 has one thread no matter how many clients there are.
- **File descriptors did NOT go away.** Both servers have 2,005 fds. Every client is still a real socket, so it's still an fd. The spec warned about this. The ulimit (10,240 fds) is still a hard limit for Month 3.
- **Memory per idle client fell from ~48 KB to ~7 KB** (whole system).
  - *Correction to our old number:* Month 2 Week 4's "~49 KB per client" was this **whole-system** figure, not VmRSS. It is made of:
    - ~11 KB of thread stack in Pulse (VmRSS);
    - a 16 KB kernel stack per thread;
    - kernel bookkeeping for the thread and the socket.
  - Month 3 has no thread, so only the socket part is left. That's ~5–7 KB, kept by the kernel, and it counts *both* ends of the connection, because the Python client lives on the same machine.
  - Pulse's own share per client is a `Connection` object, about 0.1 KB. That's too small to measure in 4 KB pages.
- **Idle CPU: `loop` 0.0% vs `busy` 99.7%.** Both use 1 thread and the same memory. The only difference is `poll()`. With 2,000 silent clients, the busy loop calls `read()` on all 2,000 over and over, all the time. The `poll()` loop sleeps.
- **Cleanup works.** After every run, threads, fds and memory went back to the BEFORE numbers, so no connections leaked. This is `remove_closed_connections()` doing its job.
- **Pulse code:** the single `std::map<int, Connection>` in [event_loop_server.hpp](../../include/event_loop_server.hpp) replaces 2,000 thread stacks.

<details>
<summary>Raw output (all three servers)</summary>

```text
ulimit -n: 10240

================ MODE: month2 (./build/pulse 8080 > /dev/null 2>&1)
===== N = 100 held connections =====
                      BEFORE      DURING       AFTER   DURING-BEFORE    per conn
threads                    1         101           1             100       1.0
open fds                   5         105           5             100       1.0
VmRSS kB                3840        4864        4728            1024      10.2 kB
VmSize kB               6992      826592      629600          819600    8196.0 kB
KernelStack kB          4352        5968        4316            1616      16.2 kB
MemAvailable kB      3190500     3185404     3187144           -5096      51.0 kB used
system context switches/s while all 100 were idle: 69
Pulse CPU while all 100 were idle: 0.0%  (100% = one whole core)

===== N = 500 held connections =====
threads                    1         501           1             500       1.0
open fds                   5         505           5             500       1.0
VmRSS kB                4728       10104        5068            5376      10.8 kB
VmSize kB             629600     4694948      629708         4065348    8130.7 kB
KernelStack kB          4316       12316        4372            8000      16.0 kB
MemAvailable kB      3187144     3164444     3193588          -22700      45.4 kB used
system context switches/s while all 500 were idle: 47
Pulse CPU while all 500 were idle: 0.0%  (100% = one whole core)

===== N = 1000 held connections =====
threads                    1        1001           1            1000       1.0
open fds                   5        1005           5            1000       1.0
VmRSS kB                5068       16204        5120           11136      11.1 kB
VmSize kB             629708     8793056      629840         8163348    8163.3 kB
KernelStack kB          4372       20256        4288           15884      15.9 kB
MemAvailable kB      3193588     3145392     3183820          -48196      48.2 kB used
system context switches/s while all 1000 were idle: 43
Pulse CPU while all 1000 were idle: 0.0%  (100% = one whole core)

===== N = 2000 held connections =====
threads                    1        2001           1            2000       1.0
open fds                   5        2005           5            2000       1.0
VmRSS kB                5120       28160        5336           23040      11.5 kB
VmSize kB             629840    16989452      630236        16359612    8179.8 kB
KernelStack kB          4288       36256        4296           31968      16.0 kB
MemAvailable kB      3183820     3087224     3185464          -96596      48.3 kB used
system context switches/s while all 2000 were idle: 46
Pulse CPU while all 2000 were idle: 0.0%  (100% = one whole core)

================ MODE: loop (./build/pulse 8080 loop > /dev/null 2>&1)
===== N = 100 held connections =====
threads                    1           1           1               0       0.0
open fds                   5         105           5             100       1.0
VmRSS kB                3840        3840        3840               0       0.0 kB
VmSize kB               6992        6992        6992               0       0.0 kB
KernelStack kB          4256        4256        4256               0       0.0 kB
MemAvailable kB      3186660     3186436     3186160            -224       2.2 kB used
Pulse CPU while all 100 were idle: 0.0%  (100% = one whole core)

===== N = 500 held connections =====
threads                    1           1           1               0       0.0
open fds                   5         505           5             500       1.0
VmRSS kB                3840        3968        3968             128       0.3 kB
MemAvailable kB      3186160     3183084     3190064           -3076       6.2 kB used
Pulse CPU while all 500 were idle: 0.0%  (100% = one whole core)

===== N = 1000 held connections =====
threads                    1           1           1               0       0.0
open fds                   5        1005           5            1000       1.0
VmRSS kB                3968        3968        3968               0       0.0 kB
VmSize kB               6992        7124        7100             132       0.1 kB
MemAvailable kB      3190064     3183540     3190836           -6524       6.5 kB used
Pulse CPU while all 1000 were idle: 0.0%  (100% = one whole core)

===== N = 2000 held connections =====
threads                    1           1           1               0       0.0
open fds                   5        2005           5            2000       1.0
VmRSS kB                3968        4096        4096             128       0.1 kB
VmSize kB               7100        7232        7200             132       0.1 kB
KernelStack kB          3904        3904        3904               0       0.0 kB
MemAvailable kB      3190836     3176532     3190852          -14304       7.2 kB used
system context switches/s while all 2000 were idle: 40
Pulse CPU while all 2000 were idle: 0.0%  (100% = one whole core)

================ MODE: busy (./build/pulse 8080 busy > /dev/null 2>&1)
===== N = 100 =====   threads 1, fds 105, Pulse CPU 100.0%, ctx switches/s 852
===== N = 500 =====   threads 1, fds 505, Pulse CPU 100.0%, ctx switches/s 313
===== N = 1000 =====  threads 1, fds 1005, Pulse CPU 99.7%, ctx switches/s 304
===== N = 2000 held connections =====
threads                    1           1           1               0       0.0
open fds                   5        2005           5            2000       1.0
VmRSS kB                3968        4096        3960             128       0.1 kB
VmSize kB               7016        7280        7016             264       0.1 kB
KernelStack kB          3936        3936        3936               0       0.0 kB
MemAvailable kB      3180640     3170780     3181408           -9860       4.9 kB used
system context switches/s while all 2000 were idle: 298
Pulse CPU while all 2000 were idle: 99.7%  (100% = one whole core)
```

(MemAvailable is the whole machine's free memory, so it's noisy: the 100-client `busy` row showed 438 KB/conn from unrelated activity. Trust the bigger counts.)

</details>

---

# Experiment C — Slow requests

### Why we run this

`poll()` wakes Pulse for **any** readiness, even one single byte. What if several clients send their requests painfully slowly, one byte at a time? Every byte wakes the loop: read 1 byte, the parser says `Incomplete`, back to sleep. **Do other clients still get served quickly, or does the trickle slow everyone down?**

### How

```bash
./build/pulse 8080 loop > /dev/null 2>&1          # T1
python3 Month3/Week3/slow_senders.py              # T2
```

The script starts **5 slow clients**, each sending a 40-byte `GET /hello` one byte every 0.1 s (about 4 s per request). Meanwhile it sends a normal `GET /health` every 0.2 s and times each one.

Optional: run it again with Pulse's log visible (`./build/pulse 8080 loop`, without `> /dev/null`). You'll see `read 1 bytes -> input_buffer now N bytes` climbing for each slow `fd`.

### What to look at

- `slow clients: _ / 5` got the right answer?
- The fast `/health` requests: **typical** and **slowest** time.

### What we saw

I ran it twice: once with the log thrown away, and once with the log saved, to count how often `poll()` woke Pulse.

| | Run 1 (log → /dev/null) | Run 2 (log saved) |
|---|---|---|
| slow clients correct | **5 / 5** | 5 / 5 |
| fast `/health` meanwhile | 21 requests, typical **0.8 ms**, slowest **6.6 ms** | typical 0.8 ms, slowest 7.4 ms |
| `read 1 bytes` lines per slow client | – | **40** (the request is 40 bytes) |
| Pulse CPU for the whole 4.35 s | – | **0.02 s** (~0.5% of one core) |

### What it means

- **The trickle didn't slow anyone down.** `/health` took 0.8 ms on average, the same as with nobody else connected.
  - The slowest was 6–7 ms. That is a one-off delay from scheduling on this laptop and WSL, not a blocked loop.
  - Compare it with what a blocked loop looks like: **4,790 ms** in Week 2 Exp E.
- **One wake-up per byte:** each slow client's request is 40 bytes, and the log shows exactly 40 `read 1 bytes` lines for it. So `poll()` woke Pulse 40 times for one request. Each time it:
  1. read 1 byte;
  2. got `Incomplete` from the parser;
  3. went back to sleep.

  That answers prediction question 3.
- **Waking up is cheap.** Across 5 clients that was 200 wake-ups in 4.35 s, and they cost 0.02 s of CPU in total. Between bytes, Pulse was asleep in `poll()`, not spinning.
- **Why it works:** a slow *client* is something Pulse waits for **at a socket**, and `poll()` is good at waiting at sockets. Each byte waits in that client's own `input_buffer` (Week 2) while the one thread serves everyone else.
- **Pulse code:** this is the `Incomplete` branch in `handle_read()`: log "stay in Reading" and return. On the next round the connection asks for `POLLIN` again.

One slow client, from the saved log:

```text
[fd 4] Client connected: 127.0.0.1:46906 -> state Reading (1 open connection(s), still 1 thread)
[fd 4] read 1 bytes -> input_buffer now 1 bytes
[fd 4] parser: Incomplete -> stay in Reading (the 1 bytes wait in input_buffer while the thread serves others)
[fd 4] read 1 bytes -> input_buffer now 2 bytes
   ... 37 more one-byte wake-ups, with /health requests served in between ...
[fd 4] read 1 bytes -> input_buffer now 40 bytes
[fd 4] parser: Complete (40 bytes): GET /hello HTTP/1.1
[fd 4] -> state Writing (200, 101 bytes to send)
[fd 4] -> state Closed (response fully sent)
```

<details>
<summary>Raw output</summary>

```text
================ C1: loop, log -> /dev/null
[  0.10 s] 5 slow clients started: 40 bytes each, one byte every 0.1 s (~4.0 s per request)
[  4.34 s] slow clients: 5 / 5 got 'Hello from Pulse!'
[  4.34 s] fast /health requests while they trickled in: 21 requests, typical 0.8 ms, slowest 6.6 ms

================ C2: loop, log -> /tmp (count wakeups)
[  0.11 s] 5 slow clients started: 40 bytes each, one byte every 0.1 s (~4.0 s per request)
[  4.35 s] slow clients: 5 / 5 got 'Hello from Pulse!'
[  4.35 s] fast /health requests while they trickled in: 21 requests, typical 0.8 ms, slowest 7.4 ms
--- cpu seconds used by pulse during C2:  (utime+stime from /proc/<pid>/stat)
0.02 s
--- 'read 1 bytes' lines per fd:
     40 [fd 9]
     40 [fd 8]
     40 [fd 6]
     40 [fd 5]
     40 [fd 4]
--- errors in log: 0
```

</details>

---

# Experiment D — Mixed workload

### Why we run this

The real world sends everything at once. This puts **every kind of client** we've met on the event loop at the same time, and checks whether **any single one can block it**:

| Group | Count | What they do | Expected |
|---|---|---|---|
| idle | 200 | connect, send nothing | (just sit there) |
| fragmented | 5 | `"GET /hea"`, 1 s pause, `"lth HTTP/1.1..."` | `OK` |
| byte by byte | 5 | a whole `GET /hello`, one byte every 0.05 s | `Hello from Pulse!` |
| `GET /slow` | 5 | the route that used to sleep 5 s | answered at once (event-loop mode) |
| normal | 30 | `GET /hello` one after another, **timed** | fast, every time |

### How

```bash
./build/pulse 8080 loop > /dev/null 2>&1          # T1
python3 Month3/Week3/mixed_workload.py            # T2
```

Optional: run it once against Month 2 (`./build/pulse 8080`). That's 215+ threads, and `/slow` really sleeps 5 s there, so its clients take 5 s.

### What to look at

- Each group's `_ / 5 correct`.
- The 30 normal `/hello`s: typical and slowest time. A big "slowest" would mean something blocked the loop.

### What we saw

I ran `loop` twice and Month 2 once for comparison:

| | `loop` run 1 | `loop` run 2 | Month 2 |
|---|---|---|---|
| fragmented | 5 / 5 | 5 / 5 | 5 / 5 |
| byte by byte | 5 / 5 | 5 / 5 | 5 / 5 |
| `GET /slow` | 5 / 5 (answered at once) | 5 / 5 | 5 / 5 (each **slept 5 s**) |
| 30 normal `/hello`: typical | **1.2 ms** | 1.4 ms | 1.2 ms |
| 30 normal `/hello`: slowest | **2.8 ms** | 2.0 ms | 16.3 ms |
| threads during the run | **1** | 1 | **211** |
| whole test took | 2.2 s | 2.2 s | 5.25 s (waiting for `/slow`) |

### What it means

- **Nothing blocked the loop.** All 245 clients were on one thread at once:
  - 200 idle, 5 fragmented, 5 byte-by-byte, 5 `/slow`, and 30 normal;
  - every group was answered correctly;
  - the slowest normal `/hello` was under 3 ms.
- **Every kind of client is now cheap for the loop:**
  - an **idle** client is never visited (Exp A/B);
  - a **fragmented** or **byte-by-byte** client is visited only when bytes arrive, and its progress waits in its `Connection` (Exp C);
  - none of them can hold the thread.
- **Month 2 gets the same answers, with 211 threads.** Its `/slow` really sleeps 5 s, which is fine there because only that client's own thread sleeps.
- **What *could* still block the loop: our own code.** A handler that sleeps, does heavy computation, or makes a slow database call holds the one thread, and `poll()` can't help with that. That's why `/slow` doesn't sleep in event-loop mode. If it did, every `/hello` here would wait ~5 s, as in Week 2 Exp E.
  - The real fix is to send slow work to worker threads (**Month 5**).

<details>
<summary>Raw output</summary>

```text
================ D1: loop, log -> /dev/null
[  0.18 s] 200 idle connections open (sending nothing)
[  0.19 s] started 5 fragmented + 5 byte-by-byte + 5 GET /slow clients
[  2.21 s]   fragmented           5 / 5 correct
[  2.21 s]   slow (byte by byte)  5 / 5 correct
[  2.21 s]   GET /slow            5 / 5 correct
[  2.21 s] 30 normal GET /hello during all this: typical 1.2 ms, slowest 2.8 ms
[  2.21 s] 200 idle connections closed

================ D2: loop again (repeat)
[  2.22 s]   fragmented           5 / 5 correct
[  2.22 s]   slow (byte by byte)  5 / 5 correct
[  2.22 s]   GET /slow            5 / 5 correct
[  2.22 s] 30 normal GET /hello during all this: typical 1.4 ms, slowest 2.0 ms

================ D3: Month 2 for comparison (./build/pulse 8080)
[  0.18 s] 200 idle connections open (sending nothing)
[  0.20 s] started 5 fragmented + 5 byte-by-byte + 5 GET /slow clients
--- Month 2 threads mid-run: Threads:	211
[  5.25 s]   fragmented           5 / 5 correct
[  5.25 s]   slow (byte by byte)  5 / 5 correct
[  5.25 s]   GET /slow            5 / 5 correct
[  5.25 s] 30 normal GET /hello during all this: typical 1.2 ms, slowest 16.3 ms
[  5.25 s] 200 idle connections closed
```

</details>

---

# Week 3 summary

<div class="key">
<b>In one line:</b> Pulse now serves every kind of client with <b>one thread, about 0.1 KB of its own memory per client, and 0% CPU when idle</b>. The Week 2 busy loop had 1 thread but used 100% CPU, and Month 2 used 2,001 threads for 2,000 clients.
</div>

**The chain, start to finish:**

| Goal | Question | Answer (measured) | What it changed in Pulse |
|---|---|---|---|
| One thread, no stuck clients (Month 3) | Week 2's loop never got stuck, but used 100% CPU. Can one thread *wait* without spinning? | Yes: `poll()` sleeps until the kernel says which sockets are ready | `run_poll_loop()` replaces the busy loop |
| A silent client must not hurt anyone (Exp A) | Does `curl` still get answered, and at what cost? | 0.8 ms, 1 thread, **0% CPU** (Month 1: timed out; busy: 99%) | silent client's `revents == 0` → `continue` |
| Clients must be cheap (Exp B) | What does an idle client cost now? | **1 fd + ~7 KB in the kernel**, no thread (Month 2: 1 thread + ~48 KB) | one `Connection` in a `std::map` instead of a thread stack |
| Slow senders must not slow others (Exp C) | Does a byte-by-byte trickle hurt fast requests? | No: `/health` 0.8 ms. 40 cheap wake-ups per 40-byte request | `Incomplete` → stay in `Reading`, bytes wait in `input_buffer` |
| Nothing should block the loop (Exp D) | Everything at once? | All 15 special clients correct, `/hello` slowest < 3 ms | `/slow` must not sleep in event-loop mode |

**Week 3 success criteria (from the spec), checked:**

1. *Why non-blocking alone busy-polls:* `busy` stayed at 99.7% CPU with 2,000 idle clients, because it asks every socket nonstop.
2. *What I/O multiplexing / `poll()` is:* one call that watches all sockets at once and sleeps until one is ready. Pulse sat in `do_sys_poll` at 0%.
3. *`POLLIN` / `POLLOUT`:* "has data or a new client" / "has room to send". Pulse asks one or the other depending on the connection's state.
4. *Why `POLLOUT` only when needed:* a socket almost always has room to send, so asking all the time would make `poll()` return at once, every time, and become the busy loop again.
5. *Why `poll()` + non-blocking go together:* `poll()` says "ready", not "finished". Each read or write must still stop at EAGAIN, so non-blocking sockets keep a partial read or write from getting stuck (Exp C: 1 byte per wake-up).
6. *Why a blocking handler still freezes the loop:* `poll()` only waits on **sockets**. A `sleep()` in our own code holds the one thread (Week 2 Exp E: 4.79 s), which is why `/slow` doesn't sleep here.

**What Week 3 did *not* solve:**

- **Every round, `poll()` gets the whole list again.** With 2,000 clients, Pulse rebuilds and passes 2,001 `pollfd`s, and the kernel checks all of them, even if only one is ready. That's fine at this size. Week 4 compares it with `select()`, and **Month 4 (`epoll`)** removes this cost.
- **One thread runs all the handlers.** Slow or heavy handler code still freezes everyone, which needs worker threads (**Month 5**).
- **fds don't go away.** Each client is still one fd, so `ulimit -n` (10,240) is still the hard ceiling.

*Setup used for these runs:* WSL2 Ubuntu, Release build of the current code in `~/pw3/build`, Month 1 built from commit `dc0ce76`. All servers were run back to back in one session (2026-11-24) with logs to `/dev/null` unless stated.
