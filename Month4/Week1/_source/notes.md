---
title: "Pulse — Month 4, Week 1: Experiments & Results"
---

<style>
details { background:#fafafa; border:1px solid #ddd; border-radius:6px; padding:0.3em 1.2em 1em; margin:1.2em 0; }
summary { cursor:pointer; font-weight:600; padding:0.6em 0; }
.key { background:#fff8e1; border-left:4px solid #f0c040; padding:0.8em 1.2em; margin:1.2em 0; }
.pulse { background:#eef6ff; border-left:4px solid #3b82f6; padding:0.6em 1.1em; margin:1em 0; border-radius:0 4px 4px 0; }
.pulse p:first-child { margin-top:0; } .pulse p:last-child { margin-bottom:0; }
</style>

<div class="key">
<b>The week in four lines:</b><br>
1. <b><code>epoll</code> fixes Month 3's problem:</b> with 4,000 idle sockets and 1 ready, one <code>poll()</code> call took <b>~1,300 µs</b>, while one <code>epoll_wait()</code> took <b>~0.65 µs</b>, the same as with 0 idle sockets (Exp H).<br>
2. <b>Level-triggered <code>epoll</code> behaves exactly like our <code>poll()</code></b>: leftover data is reported again and again until it's read (Exp C). Edge-triggered reports it <b>once</b> and then goes silent (Exp E).<br>
3. <b>The <code>EPOLLOUT</code> trap is real:</b> left on with nothing to send, it woke the loop <b>~1.4 million times a second</b> (Exp D).<br>
4. <b>A closing client can still carry a full request</b> (Exp F), and <b><code>DEL</code> must come before <code>close()</code></b>, because afterwards it fails (Exp G).
</div>

# What we built this week

| File | What it is |
|---|---|
| [Month4/Week1/epoll_basics.cpp](../epoll_basics.cpp) | one small standalone program (not part of Pulse). Each experiment makes a fresh pair of connected TCP sockets on `127.0.0.1`: **"client"** plays the browser, **"server"** plays one of Pulse's accepted sockets (non-blocking, like Pulse). It prints every `epoll_wait()` result as flag names |
| [Month4/Week1/epoll_basics.out](../epoll_basics.out) | the full output of one run: the spec's "event log" |

Pulse's own code was **not** changed this week.

**How it was run:** 2026-12-06, WSL2 Ubuntu, kernel 6.6.87, g++ `-O2`.

```bash
cd Month4/Week1
g++ -std=c++17 -O2 -Wall -o epoll_basics epoll_basics.cpp
./epoll_basics all        # or one letter: ./epoll_basics C
```

In every experiment, `fd 5` is the "server" socket: the one we registered with `epoll`.

---

# Experiment A — Adding twice, and changing something that isn't there

**What we did:** `ADD` the same socket twice, then `MOD` and `DEL` a socket that was never added, then `DEL` the same socket twice.

**What we saw:**

| Call | Result |
|---|---|
| `ADD` server fd (first time) | ok |
| `ADD` server fd **again** | **`EEXIST`** ("already in the list") |
| `MOD` a fd never added | **`ENOENT`** ("not in the list") |
| `DEL` a fd never added | **`ENOENT`** |
| `MOD` server fd → `EPOLLIN|EPOLLOUT` | ok |
| `DEL` server fd, then `DEL` it **again** | ok, then **`ENOENT`** |

**What it means:**

- The kernel keeps a real list, and it checks your requests against it. You can't add something twice, and you can't change or remove something that isn't there.
- With `poll()` this kind of mistake was impossible: Pulse rebuilt the whole list every round, so it was always right. With `epoll`, **Pulse and the kernel each keep a list, and they must agree**. Pulse's list is `connections_`. The kernel's is the interest list.
- So the errors are useful alarms. In Week 2, an `EEXIST` or `ENOENT` would mean "our bookkeeping is wrong somewhere", in the same way Month 3's `POLLNVAL` log means "bug in connection bookkeeping".

<div class="pulse">
<b>In Pulse (Week 2):</b> exactly one <code>ADD</code> per client, right after <code>connections_.emplace(...)</code>; exactly one <code>DEL</code>, right before <code>connections_.erase(it)</code>. Log an error if either one fails.
</div>

---

# Experiment B — The first event

**What we did:** registered the server socket for `EPOLLIN`, waited with nothing sent, then had the client send `"hello"` (5 bytes), waited, read everything, and waited once more.

**What we saw:**

| Moment | `epoll_wait()` returned |
|---|---|
| nothing sent yet | `n = 0` (nothing ready) |
| after `"hello"` | `n = 1`, `data.fd = 5`, **`EPOLLIN`**; 5 bytes waiting |
| after reading all 5 bytes (`read()` then said `EAGAIN`) | `n = 0` |

**What it means:**

- `epoll_wait()` hands back **only** the ready socket, and `data.fd` tells us which one, so a `connections_.find(fd)` is all Pulse needs. There's no array of everything to search through, as there was with `poll()`.
- `EPOLLIN` meant "5 bytes are here". It didn't mean "a whole request is here". That's the same readiness-not-completion rule as Month 3. In a real request, those 5 bytes could have been `"GET /"`.
- Once everything was read, the socket stopped being reported. That's what we want for an idle client: costing nothing until it sends something.

---

# Experiment C — Level-triggered: leaving data unread

**What we did:** the client sent 2,000 bytes. The server read **only 100**, then called `epoll_wait()` three more times without reading. Then it read the rest.

**What we saw:**

| Moment | Unread bytes | Reported? |
|---|---|---|
| after 2,000 bytes arrive | 2,000 | yes, `EPOLLIN` |
| read 100, wait (2nd) | 1,900 | **yes** |
| wait again (3rd) | 1,900 | **yes** |
| wait again (4th) | 1,900 | **yes** |
| read the rest (until `EAGAIN`), wait | 0 | no |

**What it means:**

- Level-triggered (the default) keeps saying "readable" **for as long as there's data**. That's exactly how `poll()` behaved in Month 3.
- So with level-triggered mode, Pulse **can never lose a client** by reading too little: the leftover data will be reported again next round.
- That's why Week 2 uses level-triggered mode. Our `handle_read` and `handle_write` were written for `poll()`, and they'll see exactly the same behavior.

---

# Experiment D — `EPOLLOUT` with nothing to send

**What we did:** changed the registration (`MOD`) from `EPOLLIN` to `EPOLLIN|EPOLLOUT` while we had nothing to write. We called `epoll_wait()` 5 times, then ran a loop for 1 second that waits with timeout `-1` ("sleep until something is ready"). Then we `MOD`ed back to `EPOLLIN`.

**What we saw:**

| Moment | Result |
|---|---|
| `EPOLLIN` only, nothing sent | not reported |
| after `MOD` to `EPOLLIN|EPOLLOUT` | reported **5 out of 5 times**, `EPOLLOUT` |
| a 1-second loop with timeout `-1` | woke up **1,394,175 times** |
| after `MOD` back to `EPOLLIN` | not reported |

**What it means:**

- A connected socket almost always has room in its send buffer, so `EPOLLOUT` is **almost always true**. If you ask for it while you have nothing to send, the "sleep" returns immediately, every time.
- 1.4 million wake-ups a second is Month 3 Week 2's busy loop again (~690k `EAGAIN`s per second back then), but this time it's caused by one wrong flag.
- With `poll()`, Pulse rebuilt the list every round, so the rule `Writing ? POLLOUT : POLLIN` was applied fresh every time. **With `epoll`, a setting stays until you change it.** Forgetting to `MOD` back after a response has been sent would leave the loop spinning forever.

<div class="pulse">
<b>In Pulse (Week 2):</b> <code>MOD</code> to <code>EPOLLOUT</code> next to <code>conn.state = ConnState::Writing</code>, and only if the first <code>write()</code> didn't send everything. Switch <code>EPOLLOUT</code> off again as soon as the output is fully sent (or the connection closes).
</div>

---

# Experiment E — Edge-triggered: the same test with `EPOLLET`

**What we did:** the same as C (2,000 bytes sent, 100 read), but registered with `EPOLLIN|EPOLLET`. Then the client sent 4 **more** bytes.

**What we saw:**

| Moment | Unread bytes | Reported? |
|---|---|---|
| after 2,000 bytes arrive | 2,000 | yes |
| read 100, wait (2nd) | 1,900 | **no** |
| wait (3rd) | 1,900 | **no** |
| wait (4th) | 1,900 | **no** |
| client sends 4 more bytes | 1,904 | **yes, once** |
| wait again | 1,904 | **no** |

**What it means:**

- Edge-triggered mode reports a socket **once, when new data arrives**, not "while there's data". The 1,900 leftover bytes were **never reported again**. If the client had been waiting for a response, that connection would have **hung forever**, with no error and no log line.
- It only woke up again because the client sent something new. A browser that has already sent its whole request sends nothing new, so it would just wait.
- So edge-triggered mode has one strict rule: **every time you're told, read until `EAGAIN`**. Pulse's `handle_read` already does this (it loops until `EAGAIN`). We're still not switching to ET this month, because level-triggered mode is the safe and simple choice the spec asks for.

---

# Experiment F — The client closes

**What we did:** three ways a client can leave, each run twice: once asking for `EPOLLIN|EPOLLRDHUP`, once asking for `EPOLLIN` only.

- **F1:** the client connects and closes without sending anything.
- **F2:** the client sends a full `GET /hello` request (32 bytes) and **immediately** closes.
- **F3:** the server sends data, and the client closes **without reading it**. The client's kernel then sends a **reset** instead of a normal goodbye.

**What we saw:**

| Case | Flags (asked `EPOLLIN|EPOLLRDHUP`) | Flags (asked `EPOLLIN` only) | Then `read()` says |
|---|---|---|---|
| F1: closes, nothing sent | `EPOLLIN|EPOLLRDHUP` | `EPOLLIN` | 0 bytes, then `0` (peer closed) |
| F2: request, then closes | `EPOLLIN|EPOLLRDHUP` | `EPOLLIN` | **32 bytes**, then `0` |
| F3: reset | `EPOLLIN|EPOLLRDHUP|EPOLLHUP|EPOLLERR` | `EPOLLIN|EPOLLHUP|EPOLLERR` | `-1`, **`ECONNRESET`** |

**What it means:**

- **F2 is the important one: the hang-up flag and a complete request arrived together.** All 32 bytes were still readable. If Pulse saw "client closed" and dropped the connection straight away, it would throw away a perfectly good request. Month 3's loop does the right thing: any of these flags sends the connection to `handle_read`, which reads everything first. That has to stay.
- **A normal close is not `EPOLLHUP`.** F1 and F2 (the client called `close()` normally) only showed `EPOLLIN`, plus `EPOLLRDHUP` when we asked for it. `EPOLLHUP` and `EPOLLERR` only showed up for the **reset** (F3), and they came even though we never asked for them.
- **Without `EPOLLRDHUP`, F1 and F2 look identical** (`EPOLLIN`). You only find out the client is gone when `read()` returns 0. `EPOLLRDHUP` tells you in the event itself that "no more bytes will come". This is new compared with `poll()`, and it's the topic of Week 3 (half-close).
- In every case, **`read()` gives the final answer**: `0` = a clean goodbye, `ECONNRESET` = an error. Pulse's `handle_read` already handles both from Month 3.

---

# Experiment G — Removing: `DEL`, `close()` without `DEL`, and the `dup()` trap

**What we did:**

- **G1:** `ADD`, then `DEL`, then the client sends `"hello"`.
- **G2:** `ADD`, then `close()` the socket **without** `DEL`, then the client sends. Then we tried `DEL` afterwards.
- **G3:** `ADD` fd 5, make a copy with `dup()` (fd 6), `close(5)` without `DEL`, then the client sends.

**What we saw:**

| Case | Reported after the client sent? | `DEL` afterwards |
|---|---|---|
| G1: `DEL` | no | – |
| G2: `close()` without `DEL` | no (closing removed it) | **`EBADF`**: fd 5 isn't open any more |
| G3: `close(5)`, but copy fd 6 still open | **yes, as `data.fd = 5`**, a number we already closed | **`EBADF`**: can't remove it now |

**What it means:**

- `DEL` works (G1). And in the normal case, `close()` removes the socket from the list by itself (G2).
- **But `DEL` after `close()` fails** (G2). So if Pulse calls `DEL` at all, it must do it **before** the `Socket` is closed. In Pulse that means before `connections_.erase(it)`, because the `Socket` destructor closes the fd inside `erase`.
- G3 shows why the "close removes it" rule has a catch: `epoll` watches the **socket**, not the **number**. While any copy of the socket is open, events keep coming for fd 5, and you can't even `DEL` it. If Pulse later reused number 5 for a new client, the event would go to the wrong `Connection`. Pulse never `dup()`s, so this can't happen today, but it's why the spec says *"removed from the interest list and closed exactly once"*: an explicit `DEL`, then `close`.

---

# Experiment H — `poll()` vs `epoll_wait()`: Month 3's problem, measured

**What we did:** watched N idle sockets plus 1 socket that always has data, and timed 2,000 wait calls, first with `poll()`, then with `epoll_wait()` (sockets registered once). We used Unix socket pairs for the idle ones because they're quick to create, and `poll()` checks them the same way. This `poll()` test is even a bit **kinder** than Pulse, because it builds the list only once instead of every round.

**What we saw** (two runs, very close):

| Idle sockets | One `poll()` call | One `epoll_wait()` call |
|---|---|---|
| 0 | 0.7 µs | 0.7 µs |
| 100 | 27–30 µs | 0.7–1.0 µs |
| 1,000 | ~300 µs | 0.7 µs |
| 2,000 | ~610 µs | 0.65 µs |
| 4,000 | **~1,300–1,400 µs** | **0.65 µs** |

**What it means:**

- **`poll()` grows in a straight line with the number of idle sockets** (each idle socket adds about 0.3 µs to *every* call). That's the Month 3 Week 4 Experiment B pattern again (0.28 → 11.8 ms per request), now isolated to the one call responsible.
- **`epoll_wait()` doesn't care how many idle sockets there are.** It took the same 0.65 µs at 0 and at 4,000. The kernel already knows which socket is ready, so there's nothing to scan.
- With 0 idle sockets they're the **same speed**. `epoll` only wins when lots of sockets are watched but few are ready. That's Week 4's main question: in a test where every socket is busy, the gap should be much smaller, and `epoll`'s extra `epoll_ctl` calls (`ADD`, `DEL`, sometimes `MOD`) come into play.

<details>
<summary>▶ Raw output (the full event log, also in epoll_basics.out)</summary>

```text
================ A - ADD twice / MOD and DEL something never added
  epoll_create1(EPOLL_CLOEXEC) -> epfd = 3 (just another fd)
  ADD server fd (first time)                       -> 0 (ok)
  ADD server fd (AGAIN)                            -> -1, errno = EEXIST (File exists)
  MOD client fd (never added)                      -> -1, errno = ENOENT (No such file or directory)
  DEL client fd (never added)                      -> -1, errno = ENOENT (No such file or directory)
  MOD server fd -> EPOLLIN|EPOLLOUT                -> 0 (ok)
  DEL server fd                                    -> 0 (ok)
  DEL server fd (AGAIN)                            -> -1, errno = ENOENT (No such file or directory)

================ B - first event: client sends "hello"
  ADD server fd, EPOLLIN                           -> 0 (ok)
  -- nothing sent yet:
  epoll_wait(nothing sent, timeout 0 ms) -> n = 0
  -- client wrote "hello" (5 bytes):
  epoll_wait(after hello, timeout 1000 ms) -> n = 1   [data.fd=5  EPOLLIN]
  unread bytes on server: 5
  read(server): 5 bytes, then EAGAIN (nothing more right now)
  epoll_wait(after reading all, timeout 0 ms) -> n = 0

================ C - level-triggered: leave data unread
  ADD server fd, EPOLLIN (level-triggered)         -> 0 (ok)
  -- client wrote 2000 bytes:
  epoll_wait(1st, timeout 1000 ms) -> n = 1   [data.fd=5  EPOLLIN]
  read only 100 bytes -> 1900 still unread
  epoll_wait(2nd, data left, timeout 0 ms) -> n = 1   [data.fd=5  EPOLLIN]
  epoll_wait(3rd, data left, timeout 0 ms) -> n = 1   [data.fd=5  EPOLLIN]
  epoll_wait(4th, data left, timeout 0 ms) -> n = 1   [data.fd=5  EPOLLIN]
  read(server): 1900 bytes, then EAGAIN (nothing more right now)
  epoll_wait(after reading all, timeout 0 ms) -> n = 0

================ D - EPOLLOUT with nothing to send
  ADD server fd, EPOLLIN                           -> 0 (ok)
  epoll_wait(EPOLLIN only, timeout 0 ms) -> n = 0
  MOD -> EPOLLIN|EPOLLOUT (nothing to send!)       -> 0 (ok)
  epoll_wait(call 1, timeout 0 ms) -> n = 1   [data.fd=5  EPOLLOUT]
  epoll_wait(call 2, timeout 0 ms) -> n = 1   [data.fd=5  EPOLLOUT]
  epoll_wait(call 3, timeout 0 ms) -> n = 1   [data.fd=5  EPOLLOUT]
  epoll_wait(call 4, timeout 0 ms) -> n = 1   [data.fd=5  EPOLLOUT]
  epoll_wait(call 5, timeout 0 ms) -> n = 1   [data.fd=5  EPOLLOUT]
  -> reported 5 out of 5 times, with nothing to write
  a loop that waits with timeout -1 (forever) woke up 1394175 times in 1 second
  MOD back -> EPOLLIN                              -> 0 (ok)
  epoll_wait(after MOD back, timeout 0 ms) -> n = 0

================ E - edge-triggered (EPOLLET): leave data unread
  ADD server fd, EPOLLIN|EPOLLET                   -> 0 (ok)
  -- client wrote 2000 bytes:
  epoll_wait(1st, timeout 1000 ms) -> n = 1   [data.fd=5  EPOLLIN]
  read only 100 bytes -> 1900 still unread
  epoll_wait(2nd, data left, timeout 0 ms) -> n = 0
  epoll_wait(3rd, data left, timeout 0 ms) -> n = 0
  epoll_wait(4th, data left, timeout 0 ms) -> n = 0
  -- client wrote 4 MORE bytes (a new 'edge'):
  epoll_wait(after new data, timeout 1000 ms) -> n = 1   [data.fd=5  EPOLLIN]
  epoll_wait(again, timeout 0 ms) -> n = 0
  read(server): 1904 bytes, then EAGAIN (nothing more right now)
  epoll_wait(after reading all, timeout 0 ms) -> n = 0

================ F1 - client closes, nothing sent (asked for EPOLLIN|EPOLLRDHUP)
  epoll_wait(after close, timeout 1000 ms) -> n = 1   [data.fd=5  EPOLLIN|EPOLLRDHUP]
  read(server): 0 bytes, then read() = 0 (peer closed)

================ F2 - client sends a request, THEN closes (asked for EPOLLIN|EPOLLRDHUP)
  epoll_wait(after request+close, timeout 1000 ms) -> n = 1   [data.fd=5  EPOLLIN|EPOLLRDHUP]
  unread bytes on server: 32 (the request is still there?)
  read(server): 32 bytes, then read() = 0 (peer closed)

================ F3 - server sent data, client closes WITHOUT reading it -> reset (asked for EPOLLIN|EPOLLRDHUP)
  epoll_wait(after reset, timeout 1000 ms) -> n = 1   [data.fd=5  EPOLLIN|EPOLLRDHUP|EPOLLHUP|EPOLLERR]
  read(server): 0 bytes, then -1 errno = Connection reset by peer

================ F1 - client closes, nothing sent (asked for EPOLLIN only)
  epoll_wait(after close, timeout 1000 ms) -> n = 1   [data.fd=5  EPOLLIN]
  read(server): 0 bytes, then read() = 0 (peer closed)

================ F2 - client sends a request, THEN closes (asked for EPOLLIN only)
  epoll_wait(after request+close, timeout 1000 ms) -> n = 1   [data.fd=5  EPOLLIN]
  unread bytes on server: 32 (the request is still there?)
  read(server): 32 bytes, then read() = 0 (peer closed)

================ F3 - server sent data, client closes WITHOUT reading it -> reset (asked for EPOLLIN only)
  epoll_wait(after reset, timeout 1000 ms) -> n = 1   [data.fd=5  EPOLLIN|EPOLLHUP|EPOLLERR]
  read(server): 0 bytes, then -1 errno = Connection reset by peer

================ G1 - DEL, then the client sends
  ADD server fd                                    -> 0 (ok)
  DEL server fd                                    -> 0 (ok)
  epoll_wait(after DEL + hello, timeout 200 ms) -> n = 0

================ G2 - close() WITHOUT DEL, then the client sends
  ADD server fd                                    -> 0 (ok)
  close(server fd) — no DEL
  epoll_wait(after close + hello, timeout 200 ms) -> n = 0
  DEL the closed fd now                            -> -1, errno = EBADF (Bad file descriptor)

================ G3 - the dup() trap: close() the registered fd, but a copy is still open
  ADD server fd                                    -> 0 (ok)
  dup(server fd 5) -> fd 6 ; close(fd 5) — no DEL
  epoll_wait(after close + hello, timeout 200 ms) -> n = 1   [data.fd=5  EPOLLIN]
  ^ reported for data.fd=5, a number we already closed
  DEL that old fd number                           -> -1, errno = EBADF (Bad file descriptor)

================ H - cost of ONE wait call with N idle sockets and 1 ready
      idle      poll() us/call  epoll_wait us/call
         0                0.70                0.69
       100               27.32                0.65
      1000              296.22                0.66
      2000              614.81                0.64
      4000             1316.64                0.65
---- H again (repeat)
         0                0.73                0.73
       100               29.76                1.05
      1000              301.28                0.71
      2000              607.57                0.66
      4000             1383.14                0.65
```

</details>

---

# What we learnt this week

**The three calls, in our own words** (the spec's "epoll notes"):

| Call | What it does | Month 3 line it replaces |
|---|---|---|
| `epoll_create1(EPOLL_CLOEXEC)` | creates an empty list **inside the kernel** and returns an fd for it | `std::vector<pollfd> fds;` |
| `epoll_ctl(epfd, ADD / MOD / DEL, fd, &ev)` | changes the kernel's list: add a socket, change what to watch for, or remove it | the `fds.push_back(...)` rebuild, now done only when something changes |
| `epoll_wait(epfd, events, max, timeout)` | sleeps until something is ready, then fills `events` with **only** the ready sockets | `poll(fds, all, timeout)` plus the "skip `revents == 0`" search |

**Level-triggered vs edge-triggered, from what we saw:**

- **Level-triggered (default):** "you'll be told **as long as** there's data". The leftover 1,900 bytes were reported every time (Exp C). This is exactly `poll()`'s behavior, so it's safe for Pulse as it is.
- **Edge-triggered (`EPOLLET`):** "you'll be told **once, when new data arrives**". The leftover 1,900 bytes were never reported again (Exp E). You must read until `EAGAIN` every time, or the connection hangs.

**The rules we'll carry into Week 2:**

1. **`ADD` once, `DEL` once.** Pulse's list (`connections_`) and the kernel's list must agree. `EEXIST` or `ENOENT` means a bookkeeping bug (Exp A).
2. **`EPOLLOUT` only while there's output to send**, and switch it off afterwards. A setting stays until you change it, and a forgotten `EPOLLOUT` means ~1.4 million wake-ups a second (Exp D).
3. **A hang-up goes to `handle_read` first**, never straight to close: the request may still be in there (Exp F2).
4. **A normal close shows up as `EPOLLIN` (+ `EPOLLRDHUP`); a reset adds `EPOLLHUP|EPOLLERR`.** `read()` gives the final answer: `0` or `ECONNRESET` (Exp F).
5. **`DEL` before `close()`**, which in Pulse means before `connections_.erase(it)` (Exp G).
6. **Keep level-triggered mode and non-blocking sockets.** Nothing in `handle_read`, `handle_write`, the parser or the router needs to change.
7. **`epoll` helps when many sockets are watched but few are ready** (Exp H: ~2,000× faster at 4,000 idle). It isn't faster when nothing is idle. Week 4 measures that on real Pulse.

**Compared with our `poll()` loop (the spec's last experiment):** `poll()` makes Pulse and the kernel redo work for **every** connection on **every** round: rebuild, copy, check, search. `epoll` moves that work to the **moments when something changes** (a new client, Reading → Writing, closing) and makes each wait cost the same no matter how many idle clients there are.

---

# Concept check, with answers

**1. Why did 5,000 idle clients make each `/hello` cost 40× more with `poll()`?**
Every `poll()` call hands the kernel the whole list, and the kernel checks every socket on it, even the idle ones. Exp H measured it: each idle socket adds about 0.3 µs to **every** call, and Pulse makes 2 calls per request. Doing nothing still costs something when you're on the list.

**2. Which three lines in the Month 3 code are where the kernel's list needs to change, and which `epoll_ctl` goes at each?**
`connections_.emplace(...)` in `accept_new_clients()` → **`ADD`**. `conn.state = ConnState::Writing` in `start_response()` → **`MOD`** to `EPOLLOUT` (only if the response didn't all go out at once). Just before `connections_.erase(it)` in `remove_closed_connections()` → **`DEL`**.

**3. In `epoll_event`, what are `events` and `data` for? Why does Pulse put the fd in `data`?**
`events` = what to watch for (when you `ADD`/`MOD`), and what happened (in `epoll_wait`'s answer). `data` is a note to yourself: the kernel never reads it and hands it back with each event. Pulse stores the fd there so it can do `connections_.find(fd)` (Exp B: `data.fd=5`).

**4. Why is there no `if (revents == 0) continue;` in the `epoll` loop?**
Because `epoll_wait()` returns **only** the ready sockets: `n = 1` in Exp B, not the whole list. Every entry is worth handling.

**5. Why must `EPOLLOUT` be switched off after sending, and why is forgetting worse with `epoll`?**
A connected socket is almost always writable, so `EPOLLOUT` is almost always true: 5/5 reports, ~1.4 million wake-ups a second (Exp D). `poll()` rebuilt the list every round, so the right setting was re-applied automatically. `epoll` keeps whatever you last set until you change it.

**6. Level-triggered vs edge-triggered in one sentence each. Which is like our `poll()` loop?**
Level-triggered: "you'll be told as long as the socket is readable" (Exp C: reported every time). Edge-triggered: "you'll be told once, when new data arrives" (Exp E: silent with 1,900 bytes left). **Level-triggered** is like `poll()`.

**7. Why do the sockets still need `set_nonblocking()`?**
`EPOLLIN` means "**some** bytes are here", not "the whole request" (Exp B: 5 bytes). A blocking `read()` asking for more could wait for the rest and freeze every other client, which was Month 1's problem. And edge-triggered mode needs "read until `EAGAIN`", which only a non-blocking socket can give you.

**8. A client sends a full request and closes straight away. What does Pulse see, and what must it not do?**
It sees `EPOLLIN|EPOLLRDHUP` (or just `EPOLLIN`), with all 32 bytes still readable (Exp F2). It must **not** close on seeing the hang-up. It must read and answer the request first. `handle_read` reads until `read()` returns 0.

**9. What's the difference between a normal close and a reset, as `epoll` reports them?**
Normal close: `EPOLLIN` (+ `EPOLLRDHUP` if asked), and `read()` returns 0. Reset: `EPOLLHUP|EPOLLERR` added on top, even though we never asked for them, and `read()` fails with `ECONNRESET` (Exp F3).

**10. Must Pulse call `DEL`, and when?**
In the normal case, `close()` removes the socket by itself (G2). But `DEL` **after** close fails with `EBADF`, and if a copy of the fd were ever open, the registration would survive the close (G3). So: an explicit `DEL` **before** `close()`, which in Pulse is before `connections_.erase(it)`.

**11. Is `epoll` always faster than `poll()`?**
No. With 0 idle sockets both took ~0.7 µs per call (Exp H). `epoll` wins when many sockets are watched and few are ready. And it adds `epoll_ctl` calls whenever something changes. Week 4 measures both cases on real Pulse.
