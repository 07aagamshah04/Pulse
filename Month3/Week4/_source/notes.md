---
title: "Pulse — Month 3, Week 4: Experiments & Results"
---

<style>
details { background:#fafafa; border:1px solid #ddd; border-radius:6px; padding:0.3em 1.2em 1em; margin:1.2em 0; }
summary { cursor:pointer; font-weight:600; padding:0.6em 0; }
.key { background:#fff8e1; border-left:4px solid #f0c040; padding:0.8em 1.2em; margin:1.2em 0; }
</style>

<div class="key">
<b>The week in four lines:</b><br>
1. <b>Fixed a real bug:</b> running out of fds sent Pulse into a <b>100% CPU</b> busy loop. Now it stays at <b>0%</b> (Exp D).<br>
2. <b>Month 3 is not faster than Month 1:</b> all three servers top out at ~7,300–7,800 <code>/hello</code>/s. Month 3's win is <b>1 thread and ~6 KB per client</b> (Exp A, C).<br>
3. <b>Found <code>poll()</code>'s limit in numbers:</b> with 5,000 idle clients connected, each request costs <b>~11 ms of CPU, 95% of it in the kernel</b>. That's the reason for <code>epoll</code> (Exp B).<br>
4. <b><code>select()</code> can't even hold Pulse's fds:</b> fd 1500 → killed by glibc, or silent memory corruption (Exp E).
</div>

# What we built this week

| File | What it is |
|---|---|
| [src/event_loop_server.cpp](../../src/event_loop_server.cpp), [include/event_loop_server.hpp](../../include/event_loop_server.hpp) | **The EMFILE fix:** new `door_paused_`. When `accept()` fails (no free fd), the door is asked about **nothing** (`events = 0`) and `poll()` gets a 1 s timeout. The door is watched again when a connection closes or the second is up |
| `Month3/Week4/emfile_trap.py` | Exp D: overloads a Pulse started with `ulimit -n 64`, and measures CPU, sleeps/s and state |
| `Month3/Week4/edge_cases.py` | Exp D: 11 misbehaving clients (vanish at every stage, garbage, too big, 404, 405), each followed by a normal `/hello`, then an fd-leak check |
| `Month3/Week4/responsiveness.py` | Exp B: holds N idle clients, times 3,000 `/hello`s one by one, and measures Pulse's CPU per request (our code vs kernel) |
| `Month3/Week4/select_experiment.cpp` | Exp E: standalone `select()` vs `poll()` and the 1,024 wall. Not part of Pulse |
| [README.md](../../README.md) | Month 3 = done: architecture diagram, syscalls, known limits, results table |

Unchanged: `Month2/Week4/hold_connections.py` (Exp A), `Month2/Week4/bench.sh` (Exp C).

**How these were run:** all on 2026-11-27, in one sitting. Release builds of the current code (`~/pw3/build`) and of Month 1 (commit `dc0ce76`). For the "before" side of the EMFILE test, a copy of the Week 3 binary (`~/pw3/w3bin`) was used. Logs went to `/dev/null` unless stated.

---

# How to run the tests yourself

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build
```

| Exp | T1: Pulse | T2: client |
|---|---|---|
| A | `./build/pulse 8080 > /dev/null 2>&1`, then again with `loop` | `python3 Month2/Week4/hold_connections.py --counts 100 500 1000 2000` |
| B | same two servers | `python3 Month3/Week4/responsiveness.py --idle 0 1000 2000 5000` |
| C | Month 1, Month 2, Month 3 (`loop`), one after another | `bash Month2/Week4/bench.sh month3 8080 20000 1 10 50 100 200` (label = which server) |
| D | `(ulimit -n 64; exec ./build/pulse 8080 loop > /tmp/pulse.log 2>&1)` | `python3 Month3/Week4/emfile_trap.py`, then (normal Pulse) `python3 Month3/Week4/edge_cases.py` |
| E | – | `g++ -std=c++17 -O2 Month3/Week4/select_experiment.cpp -o sel && ./sel` (and again with `-U_FORTIFY_SOURCE`) |

---

# Experiment A — Idle connection scaling, Month 2 vs Month 3

### Why we run this

Week 3 measured this once. The spec wants it in the final Month 3 report, measured again **in the same session** as the benchmark. It also checks the spec's warning: *"Do not assume memory usage is zero or that file descriptors disappear."*

### What we saw

| Idle clients | Month 2 threads | Month 3 threads | fds (both) | Month 2 memory / client | Month 3 memory / client | CPU (both) |
|---|---|---|---|---|---|---|
| 100 | 101 | **1** | 105 | – | 4.8 KB | 0% |
| 500 | 501 | **1** | 505 | 44.5 KB | 7.0 KB | 0% |
| 1,000 | 1,001 | **1** | 1,005 | 48.3 KB | 5.3 KB | 0% |
| 2,000 | 2,001 | **1** | 2,005 | 49.7 KB | 7.2 KB | 0% |

(Memory = whole-system MemAvailable used per client. Pulse's own VmRSS: Month 2 ~11.5 KB/client, Month 3 ~0.1 KB.)

### What it means

- **The same picture as Week 3, so it's repeatable:** 1 thread instead of N+1, and ~5–7 KB per client instead of ~45–50 KB.
- **fds don't disappear.** Exactly 1 per client in both servers. A non-blocking socket is still a socket.
- **Memory isn't zero either.** The ~6 KB that's left is the kernel's own socket bookkeeping. Pulse's `Connection` adds only ~0.1 KB.
- Everything went back to the BEFORE numbers afterwards (raw output), so there are no leaks.

<details>
<summary>Raw output</summary>

```text
################ EXPERIMENT A — month2
===== N = 500 held connections =====
threads                    1         501           1             500       1.0
open fds                   5         505           5             500       1.0
VmRSS kB                4728       10360        5208            5632      11.3 kB
MemAvailable kB      3195064     3172816     3193764          -22248      44.5 kB used
Pulse CPU while all 500 were idle: 0.0%  (100% = one whole core)
===== N = 1000 held connections =====
threads                    1        1001           1            1000       1.0
open fds                   5        1005           5            1000       1.0
VmRSS kB                5208       16344        5404           11136      11.1 kB
MemAvailable kB      3193764     3145488     3195620          -48276      48.3 kB used
Pulse CPU while all 1000 were idle: 0.0%  (100% = one whole core)
===== N = 2000 held connections =====
threads                    1        2001           1            2000       1.0
open fds                   5        2005           5            2000       1.0
VmRSS kB                5404       28316        5596           22912      11.5 kB
MemAvailable kB      3195620     3096296     3191436          -99324      49.7 kB used
Pulse CPU while all 2000 were idle: 0.0%  (100% = one whole core)
(the N = 100 block scrolled off the terminal)

################ EXPERIMENT A — loop
===== N = 100 held connections =====
threads                    1           1           1               0       0.0
open fds                   5         105           5             100       1.0
VmRSS kB                3840        3840        3840               0       0.0 kB
MemAvailable kB      3196580     3196104     3195824            -476       4.8 kB used
Pulse CPU while all 100 were idle: 0.0%  (100% = one whole core)
===== N = 500 held connections =====
threads                    1           1           1               0       0.0
open fds                   5         505           5             500       1.0
VmRSS kB                3840        3968        3968             128       0.3 kB
MemAvailable kB      3195824     3192332     3194500           -3492       7.0 kB used
Pulse CPU while all 500 were idle: 0.0%  (100% = one whole core)
===== N = 1000 held connections =====
threads                    1           1           1               0       0.0
open fds                   5        1005           5            1000       1.0
VmRSS kB                3968        3968        3968               0       0.0 kB
MemAvailable kB      3194500     3189228     3197232           -5272       5.3 kB used
Pulse CPU while all 1000 were idle: 0.0%  (100% = one whole core)
===== N = 2000 held connections =====
threads                    1           1           1               0       0.0
open fds                   5        2005           5            2000       1.0
VmRSS kB                3968        4096        4096             128       0.1 kB
MemAvailable kB      3197232     3182892     3195200          -14340       7.2 kB used
Pulse CPU while all 2000 were idle: 0.0%  (100% = one whole core)
```

</details>

---

# Experiment B — Responsiveness with many idle clients

### Why we run this

The Week 4 doc, Part 4, made a prediction: every `poll()` round makes the kernel check **every** connection, even when only one is active. Idle clients cost 0% CPU while **nothing** happens (Exp A). **But what do they cost when traffic is flowing?** If the prediction is right, each `/hello` should cost Month 3 more CPU and more time the more idle clients are connected. Month 2 should not care, because its idle threads are just asleep.

### How

`responsiveness.py`: hold N idle clients, then send 3,000 `/hello`s **one at a time**, timing each, and read Pulse's CPU time before and after. In a second run the CPU is split into *user* (Pulse's own code) and *kernel* (syscalls). Last, `strace -c` counted the syscalls per request.

### What we saw

| Idle clients connected | Month 2: `/hello` p50 | Month 2: CPU / request | Month 3: `/hello` p50 | Month 3: CPU / request | of which in the kernel |
|---|---|---|---|---|---|
| 0 | 0.75 ms | 0.21 ms | **0.58 ms** | 0.28 ms | 0.24 ms |
| 1,000 | 0.80 ms | 0.26 ms | 1.67 ms | 1.72 ms | – |
| 2,000 | 0.81 ms | 0.26 ms | **3.22 ms** | **3.28 ms** | 3.13 ms (95%) |
| 5,000 | **crashed: couldn't create threads** | – | **11.7 ms** | **11.8 ms** | 11.2 ms (95%) |

`strace` with 2,000 idle clients: **2 `poll()` calls per `/hello`** (1,000 extra `poll()` calls for 500 requests).

### What it means

- **The prediction was right, and the effect is big.** Month 3's CPU per request grew almost in a straight line with the number of idle clients: 0.28 → 1.7 → 3.3 → 11.8 ms. At 5,000 idle clients Pulse could only serve **~85 `/hello`/s**, one at a time, using a whole core.
- **It's the kernel, not our code.** 95% of that time is *kernel* time. Our own code rebuilding the 5,000-entry list costs only ~0.6 ms. Each `/hello` takes 2 `poll()` rounds:
  1. one to see the door is ready;
  2. one to see the request arrived.

  In each round the kernel goes through all 5,001 sockets: looks each one up, asks it "ready?", and hooks Pulse onto its wait list, then unhooks all 5,001 when Pulse wakes up. That's about **1 µs per socket per round**.
- **Month 2 doesn't care how many idle clients there are** (0.75 → 0.81 ms). Its idle threads are asleep in their own `read()`, and nobody looks at them.
- **…until it runs out of threads.** At 5,000 Month 2 failed: `could not start a thread for this connection: Resource temporarily unavailable` ×724. The limit wasn't fds or memory. It was the cgroup's **`pids.max` = 4,288** tasks (threads count as tasks) for the way these tests were launched. (In your own terminal the cap is the user's `pids.max` = 9,433.)
- **So both designs have a ceiling, for different reasons:** Month 2 runs out of threads, and Month 3 gets slower the more connections are open. Month 4's `epoll` is built for exactly this. It registers each socket once and returns only the ready ones, so the cost per round no longer depends on how many idle clients there are.

<details>
<summary>Raw output</summary>

```text
################ EXPERIMENT B — month2
Pulse PID 4123, port 8080, 3000 sequential GET /hello per row
  idle  threads   p50 ms   p99 ms   max ms    req/s  Pulse CPU/request  wrong
     0        1    0.746    1.131     1.70     1465           210.0 us      0
  1000     1001    0.797    1.177    17.25     1211           263.3 us      0
  2000     2001    0.805    1.121     1.84     1216           256.7 us      0
Traceback (most recent call last):
  ...
ConnectionResetError: [Errno 104] Connection reset by peer        <- at 5000 idle

######## Month 2 at 5000 again, log kept
    724 could not start a thread for this connection: Resource temporarily unavailable — dropping it
limits:  ulimit -n 10240 | threads-max 28587 | cgroup /init.scope pids.max: 4288 | user-1000.slice pids.max: 9433

################ EXPERIMENT B — loop
  idle  threads   p50 ms   p99 ms   max ms    req/s  Pulse CPU/request  wrong
     0        1    0.579    1.022     2.00     1627           276.7 us      0
  1000        1    1.668    2.546    14.44      576          1720.0 us      0
  2000        1    3.220    4.351     8.50      304          3280.0 us      0
  5000        1   10.338   16.060    34.96       93         10803.3 us      0

######## loop, user vs kernel split (1000 requests per row)
  idle  threads   p50 ms   p99 ms   max ms    req/s  CPU per request (user = our code, kernel = syscalls)
     0        1    0.560    1.024     2.44     1679       290 us =    50 user +   240 kernel
  2000        1    3.238    4.241     4.77      304      3290 us =   160 user +  3130 kernel
  5000        1   11.709   15.648    25.03       85     11790 us =   590 user + 11200 kernel

######## strace -c, Pulse started under strace (attaching is blocked here), 2000 idle
===== 2000 idle + 0 requests
 calls  syscall
  4002  fcntl
  2014  accept   (14 errors = EAGAIN)
  1141  read
    17  poll
===== 2000 idle + 500 requests
  1017  poll        <- 1000 more = 2 per request (~1 ms each under strace)
  5002  fcntl
  3014  accept   (514 errors = EAGAIN: "nobody else waiting")
  2264  read     (500 errors = EAGAIN after each request)
```

</details>

---

# Experiment C — Throughput: Month 1 vs Month 2 vs Month 3

### Why we run this

The spec's benchmark, and the Week 4 doc's question: **for quick `/hello`s, where does Month 3 land?** Month 1 does no extra work. Month 2 creates a thread per request. Month 3 does `poll()` rounds, `fcntl`, and map inserts and erases. It also asks whether the number we see is **Pulse's** limit or **`ab`'s**.

### How

1. `bench.sh` (`ab -n 20000`, 5 concurrency levels): Month 1 → 2 → 3, then the whole round again.
2. Because `ab` showed 99% CPU, a second test ran **3 `ab`s at the same time** (`-c 30` each) against each server, twice, to take the load tool out of the way.

### What we saw

**One `ab`** (round 2; round 1 within ±5%):

| Clients at once | 1 | 10 | 50 | 100 | 200 |
|---|---|---|---|---|---|
| Month 1 req/s | 2,000 | 4,624 | 5,427 | 5,497 | 5,476 |
| Month 2 req/s | 1,452 | 3,134 | 3,701 | 3,715 | 3,684 |
| Month 3 req/s | 1,787 | 4,214 | 4,247 | 4,303 | 4,762 |
| `ab`'s own CPU | 51–71% | **98–99%** | 98–99% | 98–99% | 98–99% |
| Month 1 slowest | 17 ms | 4 ms | 13 ms | 41 ms | **1,067 ms** |
| Month 2 slowest | 2 ms | 17 ms | 29 ms | 42 ms | 105 ms |
| Month 3 slowest | 2 ms | 4 ms | 17 ms | 30 ms | **53 ms** |

**Three `ab`s at once** (two runs each):

| | Combined req/s | Pulse CPU |
|---|---|---|
| Month 1 | **7,669 / 7,805** | 98% (its one core is full) |
| Month 2 | 7,403 / 7,448 | 108% (many threads, but the main thread's accept loop limits it) |
| Month 3 | 7,358 / 7,179 | 98% (its one core is full) |

### What it means

- **With one `ab`, the table mostly measures `ab`.** At 99% CPU it can't send faster, so the differences come from how much work each server makes `ab` wait for. Month 1 looked 25% faster than Month 3, and that's misleading.
- **With the load tool out of the way, all three land within ~7%: about 7,200–7,800 req/s.** Month 1 and Month 3 are each limited by **one full core**. Month 3 does a bit more per request: 2 `poll()` rounds, 2 `fcntl` calls, and an extra `EAGAIN` from `read` and `accept` (Exp B's `strace`). So it's slightly slower than Month 1. **Month 3 is not a speed upgrade.**
- **Month 3 never makes anyone wait seconds.** At 200 clients, Month 1's slowest request took **1,067 ms**: its one thread was busy, the listen queue overflowed, and a client had to retry its connection a second later. Month 3 accepts *everyone waiting* every round (`accept` until `EAGAIN`), so its slowest was 53–70 ms.
- **Month 2 is the slowest with one `ab`** because it creates and destroys a thread for every request. That's ~19,000 context switches/s, against ~6,500 for Month 3.
- This matches the spec: *"Do not optimize just to increase requests per second."* Month 3's win is **resources** (Exp A), not speed.

<details>
<summary>Raw output: bench.sh, both rounds</summary>

```text
################ ROUND 1
label        c     req/s   p50   p95   p99    max failed   main%   proc%  peakThr   peakRSS      cs/s    ab%
month1       1    2026.3     0     1     1      7      0     45%     45%        1      3840     10611    72%
month1      10    4558.8     2     3     3     12      0     47%     47%        1      3840      3988    99%
month1      50    5174.3     9    12    15     23      0     44%     44%        1      3840      1619    98%
month1     100    5124.4    19    24    27     32      0     41%     41%        1      3840      1253    98%
month1     200    5449.2    31    38    41   1075      0     42%     42%        1      3840      1130    98%
month2       1    1424.1     1     1     1     18      0     26%     28%        2      4096     10603    51%
month2      10    3155.3     3     4     4     21      0     50%     86%       10      4472     18269    99%
month2      50    3670.7    13    15    16     28      0     61%    113%       41      5200     19755    99%
month2     100    3667.1    27    30    31     33      0     63%    117%       86      5748     19471    99%
month2     200    3687.4    54    59    60     65      0     64%    118%      178      6624     19208    99%
month3       1    1776.5     0     1     1      4      0     49%     49%        1      3840      8602    63%
month3      10    4239.0     2     3     3      7      0     62%     62%        1      3840      6514    98%
month3      50    4226.0    12    13    15     17      0     61%     61%        1      3840      6563    99%
month3     100    4306.6    23    26    27     30      0     67%     67%        1      3840      6537    99%
month3     200    4791.1    41    47    62     70      0     80%     80%        1      3840      4750    99%
################ ROUND 2
month1       1    2000.3     0     1     1     17      0     44%     44%        1      3840     10121    71%
month1      10    4623.8     2     3     3      4      0     47%     47%        1      3840      3980    98%
month1      50    5426.5     9    11    12     13      0     45%     45%        1      3840      1677    98%
month1     100    5496.7    18    20    22     41      0     43%     43%        1      3840      1294    98%
month1     200    5476.0    32    39    43   1067      0     42%     42%        1      3840      1120    98%
month2       1    1452.0     1     1     1      2      0     26%     28%        2      4352     10910    51%
month2      10    3133.6     3     4     4     17      0     49%     84%        9      4560     18171    99%
month2      50    3700.6    13    15    17     29      0     62%    117%       45      5380     19891    99%
month2     100    3715.0    26    30    34     42      0     64%    119%       83      5776     19746    99%
month2     200    3684.2    53    60    63    105      0     64%    121%      152      6740     19248    99%
month3       1    1787.1     0     1     1      2      0     49%     49%        1      3840      8536    62%
month3      10    4213.7     2     3     3      4      0     60%     60%        1      3840      6494    99%
month3      50    4246.8    12    14    15     17      0     61%     61%        1      3840      6503    99%
month3     100    4302.9    23    26    27     30      0     66%     66%        1      3840      6508    99%
month3     200    4762.0    41    47    49     53      0     80%     80%        1      3840      4792    99%
```

</details>

<details>
<summary>Raw output: three ab's at once</summary>

```text
month1   combined   7669 req/s   (each ab: 2583.03 2581.68 2581.74 )  failed 0   Pulse CPU 98%
month2   combined   7403 req/s   (each ab: 2489.00 2488.06 2488.50 )  failed 0   Pulse CPU 108%
month3   combined   7358 req/s   (each ab: 2472.13 2473.60 2472.87 )  failed 0   Pulse CPU 98%
month1   combined   7805 req/s   (each ab: 2624.33 2625.61 2625.22 )  failed 0   Pulse CPU 98%
month2   combined   7448 req/s   (each ab: 2503.75 2504.48 2503.10 )  failed 0   Pulse CPU 108%
month3   combined   7179 req/s   (each ab: 2411.49 2414.96 2416.22 )  failed 0   Pulse CPU 98%
```

(each `ab -n 15000 -c 30`, all three started together; combined = 45,000 / wall time)

</details>

---

# Experiment D — Descriptors, the EMFILE trap, and misbehaving clients

### Why we run this

The Week 4 doc, Part 5, listed the gaps in the loop. Some paths are written but were never tested: disconnects at every stage, and garbage. One is a real bug: **running out of fds**, where `poll()` keeps reporting the door as ready, and Pulse busy-loops again. **Is the loop solid, and does the fix work?**

### D1 — Descriptor behavior

| | threads (`ps -T`) | open fds | `ss` |
|---|---|---|---|
| idle | 1 | 5 (0, 1, 2, the door = fd 3, and a terminal fd from WSL) | `LISTEN … users:(("pulse",pid=441,fd=3))` |
| 300 idle clients | **1** | **305** | 300 established connections |
| after they close | 1 | **5** | – |

The thread count stays at 1, fds grow by exactly 1 per client, and they go back to the baseline afterwards. All three spec checks pass.

### D2 — The EMFILE trap, before and after the fix

Pulse started with `ulimit -n 64`, then 80 idle clients, so 16+ can't be `accept()`ed and wait in the listen queue:

| Phase | Week 3 code (before) | Week 4 code (after) |
|---|---|---|
| 0. nothing connected | 0.0% CPU, `S do_sys_poll` | 0.0%, `S do_sys_poll` |
| 1. 80 clients, fds full (64) | **100.3% CPU, `R`, 0 sleeps/s** | **0.0%, `S do_sys_poll`, 1 sleep/s** |
| 2. 10 closed (10 fds freed) | **100.3%, `R`** | 0.0%, `S`. Pulse took 10 more from the queue, then paused again |
| 3. all closed | 0.0% | 0.0% |
| `/hello` afterwards | OK | OK |

New log lines:

```text
accept: Too many open files -> pausing the door until an fd is free (logged once until accept() works again)
an fd was freed -> watching the door again
```

**What it means:**

- **The bug was real.** With its fds full, the Week 3 code sat at **100% CPU in state `R`, never sleeping**, with nothing useful to do. It's Week 2's busy loop, caused this time by the door: a waiting client keeps it "ready", `poll()` returns at once, and `accept()` fails, over and over.
- **The fix works.** Leaving the door out of the `poll()` list while `accept()` can't succeed puts Pulse back to **sleep in `do_sys_poll` at 0%**. It wakes about **once a second** to retry (the 1 s timeout), and right away when a connection closes. It's the same rule as `POLLOUT`: **never ask `poll()` about something that's always "ready" but that you can't act on.**
- Clients over the limit still have to wait in the queue. Nothing can serve them without a free fd. But Pulse no longer burns a core while they wait.

### D3 — Misbehaving clients (`edge_cases.py`)

| Case | Pulse answered / did | `/hello` right after |
|---|---|---|
| disconnect before sending anything | closed it ("client closed before completing a request") | OK |
| disconnect mid-request (`GET /hel`) | closed it | OK |
| disconnect mid-`/big` (16 MiB), normal close | `write: Broken pipe` (**EPIPE**) → closed | OK |
| disconnect mid-`/big`, TCP reset | `write: Connection reset by peer` (**ECONNRESET**) → closed | OK |
| `HELLO` | 400 Bad Request | OK |
| `GET /hello FTP/1.0` | 400 | OK |
| header line without `:` | 400 | OK |
| `Content-Length: abc` | 400 | OK |
| 1.1 MiB request, never finished | 400 ("Request exceeded 1048576 bytes") | OK |
| `GET /nope` | 404 | OK |
| `DELETE /hello` | 405 | OK |

**11 / 11 passed. Pulse still alive, open fds 5 before and 5 after: no leak.**

**What it means:**

- **Every exit path ends in `Closed` → erased → fd closed.** Whether a client vanishes before, during, or after its request, `remove_closed_connections()` cleans it up.
- **The two `/big` cases are the dangerous ones.** Pulse had sent 1.3 MB of 16 MB when the client vanished, and the next `write()` got `EPIPE` / `ECONNRESET`. Without `signal(SIGPIPE, SIG_IGN)` (main.cpp, since Month 2 Week 2), that `write()` would have **killed the whole server**, along with every other client on the one thread.
- Garbage and oversized requests get a proper `400` and don't affect anyone else.

<details>
<summary>Raw output (D1, D2, D3)</summary>

```text
================ descriptor behavior, idle
LISTEN 0  128  0.0.0.0:8080  0.0.0.0:*  users:(("pulse",pid=441,fd=3))
fds: 5
    0 -> /dev/null
    1 -> /tmp/edge.log
    2 -> /tmp/edge.log
    3 -> socket:[11212]
    7 -> /dev/ptmx
    PID    SPID TTY          TIME CMD
    441     441 pts/0    00:00:00 pulse
================ with 300 idle clients
fds: 305
    PID    SPID TTY          TIME CMD
    441     441 pts/0    00:00:00 pulse
established server-side TCP connections: 300
after they close -> fds: 5

================ w3bin binary (Week 3, BEFORE the fix)
Pulse PID 320, its fd limit (ulimit -n): 64
phase                                            CPU  sleeps/s   fds   state seen (R/S + wchan)
0. nothing connected                            0.0%       0.0     4   S do_sys_poll
1. 80 idle clients (over the limit)           100.3%       0.0    64   R 0
2. 10 of them closed (10 fds freed)           100.3%       0.0    64   R 0
3. all closed                                   0.0%       0.0     4   S do_sys_poll
afterwards, GET /hello -> Hello from Pulse!

================ build binary (Week 4, AFTER the fix)
Pulse PID 405, its fd limit (ulimit -n): 64
phase                                            CPU  sleeps/s   fds   state seen (R/S + wchan)
0. nothing connected                            0.0%       0.0     4   S do_sys_poll
1. 80 idle clients (over the limit)             0.0%       1.0    64   S do_sys_poll
2. 10 of them closed (10 fds freed)             0.0%       1.3    64   S do_sys_poll
3. all closed                                   0.0%       0.0     4   S do_sys_poll
afterwards, GET /hello -> Hello from Pulse!

================ edge cases
Pulse PID 441, open fds before: 5
case                                       Pulse answered / did                         ok   /hello after
disconnect before sending anything         client closed with 0 bytes sent              yes  OK
disconnect mid-request ('GET /hel')        client closed after 'GET /hel'               yes  OK
disconnect mid-response (/big, close)      client read 65536 bytes of /big, then close() yes  OK
disconnect mid-response (/big, RST)        client read 65536 bytes of /big, then RST    yes  OK
garbage: 'HELLO'                           HTTP/1.1 400 Bad Request                     yes  OK
bad version: 'GET /hello FTP/1.0'          HTTP/1.1 400 Bad Request                     yes  OK
header line without ':'                    HTTP/1.1 400 Bad Request                     yes  OK
Content-Length: abc                        HTTP/1.1 400 Bad Request                     yes  OK
request > 1 MiB, never finished            HTTP/1.1 400 Bad Request                     yes  OK
unknown path: GET /nope                    HTTP/1.1 404 Not Found                       yes  OK
wrong method: DELETE /hello                HTTP/1.1 405 Method Not Allowed              yes  OK
11 / 11 cases passed
Pulse still alive: yes   open fds after: 5 (before: 5)  -> no leak

--- Pulse log, the /big and malformed cases
[fd 4] parser: Complete (30 bytes): GET /big HTTP/1.1
[fd 4] partial write: write() took 1297728 of 16777306 bytes offered -> bytes_written 1297728 / 16777306
[fd 4] write: Broken pipe
[fd 4] parser: Complete (30 bytes): GET /big HTTP/1.1
[fd 4] partial write: write() took 1297728 of 16777306 bytes offered -> bytes_written 1297728 / 16777306
[fd 4] write: Connection reset by peer
[fd 4] parser: Malformed (9 bytes) — responding 400 Bad Request.
[fd 4] Request exceeded 1048576 bytes without completing — responding 400 Bad Request.
```

</details>

---

# Experiment E — `select()` vs `poll()`

### Why we run this

To see the Week 4 doc's Parts 1–3 happen for real instead of taking them on trust: `select()` **overwrites** what you give it, and it **can't handle fd numbers of 1,024 or more**. Week 3's Pulse reached fd 2004.

### What we saw

Three connected sockets, fd 5 (A), fd 8 (B), fd 10 (C). Only B has data:

| | Before the call | After the call |
|---|---|---|
| `select()` read bitmap | 5=1, 8=1, 10=1 | 5=**0**, 8=1, 10=**0** |
| `select()` timeout | 2 s 0 µs | 1 s 999,993 µs (overwritten) |
| `poll()` `events` | POLLIN ×3 | POLLIN ×3 (**untouched**) |
| `poll()` `revents` | 0 ×3 | 0, **POLLIN**, 0 |
| `select()` asking "writable?" for all 3 | – | **3 at once**, with nothing to write |

`sizeof(fd_set)` = **128 bytes = 1,024 bits**. `sizeof(pollfd)` = **8 bytes**.

The same socket moved to **fd 1500** (`dup2`):

| | Result |
|---|---|
| `poll()` on fd 1500 | works: `revents = POLLIN` |
| `FD_SET(1500)`, normal build (`_FORTIFY_SOURCE=3`) | **killed**: `*** bit out of range 0 - FD_SETSIZE on fd_set ***: terminated` (SIGABRT) |
| `FD_SET(1500)`, built with `-U_FORTIFY_SOURCE` | **no error at all**, but it wrote `0x10` into `neighbour[59]`, memory *after* the `fd_set` (bit 1500 − 1024 = 476 → byte 59) |

### What it means

- **`select()` destroys its input.** A and C were wiped from the bitmap, and the timeout was rewritten. To ask again you must rebuild both. `poll()` keeps `events` and writes the answer into `revents`.
- **The `POLLOUT` trap exists in `select()` too.** Asking "writable?" returns every socket at once, so the "only ask while Writing" rule doesn't depend on the API.
- **The 1,024 wall is real, and it's worse than "doesn't work".** In a normal Ubuntu build, glibc **kills the process**. Without that check, `FD_SET` **silently corrupts the memory next to the set**, which is the worst kind of bug. A `select()` version of Pulse would have died during Week 3's Experiment B (fd 2004). `poll()` handled fd 1500 like any other.
- **Both are readiness tools with the same cost model.** You hand over the whole set every call, and the kernel checks all of it. That's Exp B's 11 ms per request at 5,000 clients.
- A small extra lesson: the first "no checking" run printed *"nothing changed?"*. The out-of-bounds write is undefined behaviour, so the optimizer assumed the neighbour memory couldn't have changed and never re-read it. We needed `volatile` to see the corruption.

<details>
<summary>Raw output</summary>

```text
===== WITH _FORTIFY_SOURCE (default Ubuntu -O2)
PART 1 — the same question, asked with select() and with poll()
  server-side sockets: A = fd 5, B = fd 8, C = fd 10.  Only B has data waiting.

  select(max_fd + 1 = 11, &readfds, NULL, NULL, &timeout)
    readfds BEFORE:         fd 5=1  fd 8=1  fd 10=1
    timeout BEFORE:         2 s 0 us
    returned 1 (number of ready fds)
    readfds AFTER:          fd 5=0  fd 8=1  fd 10=0
    timeout AFTER:          1 s 999993 us   <- overwritten too (Linux: time left)
    -> A and C were ERASED from our set. To ask again, we must rebuild it from scratch.
    sizeof(fd_set) = 128 bytes = 1024 bits = FD_SETSIZE 1024: fds 0..1023, no more

  poll(pfds, 3, 2000)      (sizeof(pollfd) = 8 bytes each)
    BEFORE  fd 5: events=POLLIN revents=0
    BEFORE  fd 8: events=POLLIN revents=0
    BEFORE  fd 10: events=POLLIN revents=0
    returned 1
    AFTER   fd 5: events=POLLIN revents=0
    AFTER   fd 8: events=POLLIN revents=POLLIN
    AFTER   fd 10: events=POLLIN revents=0
    -> events is untouched: the same array can be passed again as it is.

  select() asking 'which are WRITABLE?' -> returned 3 at once, nothing to write on any.
    -> Week 3's POLLOUT trap, same in select(): only ask while there IS something to write.

PART 2 — the 1,024 wall (Week 3 Experiment B reached fd 2004)
  poll() on fd 1500: returned 1, revents=POLLIN   -> no limit, works
  this build: _FORTIFY_SOURCE=3 (glibc checks FD_SET's fd number)
  FD_SET(1500, &set) in a child process...
*** bit out of range 0 - FD_SETSIZE on fd_set ***: terminated
    child was KILLED by signal 6 (Aborted): glibc refused fd 1500 >= FD_SETSIZE

===== WITHOUT _FORTIFY_SOURCE (-U_FORTIFY_SOURCE)
  poll() on fd 1500: returned 1, revents=POLLIN   -> no limit, works
  this build: no _FORTIFY_SOURCE (FD_SET does no checking at all)
  FD_SET(1500, &set) in a child process...
    child: no crash, but FD_SET wrote 0x10 into neighbour[59] — memory
           that ISN'T the fd_set (bit 1500 - 1024 = 476 -> byte 59). Silent corruption.
```

</details>

---

# Month 3 report (the spec's section 10 table, measured)

All from this session, except where noted.

| Metric | Month 2 | Month 3 |
|---|---|---|
| Architecture | thread per connection | single-threaded `poll()` event loop |
| Threads | 1 + 1 per client (2,001 at 2,000) | **1**, always |
| File descriptors | 1 per client | 1 per client (**same**) |
| Per-connection thread stack | yes: 8 MB reserved, ~11 KB used, + 16 KB kernel stack | **no** |
| Silent client | isolated by its own thread (`/hello` 1.6 ms, Week 3) | ignored by `poll()` (`/hello` 0.8 ms, 0% CPU, Week 3) |
| Idle CPU (2,000 clients) | 0% | **0%** |
| Connection state | worker's stack + local variables | explicit `Connection` (`std::map<int, Connection>`) |
| Memory per idle client (whole system) | ~45–50 KB | **~5–7 KB** |
| Most idle clients here | ~4,280 (threads: cgroup `pids.max`) | fd limit (10,240) |
| Throughput, `/hello`, one `ab` | ~3,700 req/s | ~4,300 req/s (`ab` at 99%: `ab`'s limit) |
| Throughput, `/hello`, three `ab`s | ~7,400 req/s | ~7,300 req/s (1 core full) |
| p50 / p99, c=100 | 26 / 34 ms | 23 / 27 ms |
| Slowest, c=200 | 65–105 ms | 53–70 ms |
| `/hello` with 5,000 idle clients connected | couldn't create threads | works, but **11.7 ms** each (`poll()` scanning) |

# Week 4 summary

| Goal | Question | Answer (measured) | What it changed in Pulse |
|---|---|---|---|
| Understand `select()` (spec) | How is it different from `poll()`, and why was it replaced? | It overwrites its input, and fd ≥ 1024 → crash or memory corruption (fd 1500 tested) | nothing. Confirms `poll()` was the right choice |
| A solid loop (spec: cleanup) | Is there a hidden way back to busy-looping? | **Yes:** EMFILE → 100.3% CPU, state `R` | `door_paused_`: 0% CPU, 1 wake-up/s |
| A solid loop (spec: tests) | Do disconnects and garbage clean up? | 11/11, no fd leak, server alive | nothing needed. The tests are now in `edge_cases.py` |
| Compare honestly (spec: benchmark) | Is Month 3 faster? | **No:** ~7,300 vs ~7,400–7,800, all near one core. But no 1-second stalls | nothing. "Don't optimize for req/s" |
| Know the limit (spec: why epoll) | What does `poll()` cost with many connections? | `/hello` costs 0.28 → 11.8 ms of CPU from 0 → 5,000 idle clients, 95% in the kernel, 2 `poll()`s per request | the motivation for **Month 4** |

**Month 3, in one line:** Pulse now serves thousands of clients with **one thread and ~6 KB each**, never gets stuck on a slow or silent client, and never spins. Its remaining weaknesses are known and measured:

- **`poll()` scans everything** (Month 4: `epoll`);
- **one thread runs every handler** (Month 5: worker pool);
- **no idle timeout**, which is a deliberate limit.
