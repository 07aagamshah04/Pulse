---
title: "Pulse — Month 4, Week 1: Concepts"
subtitle: "From your poll() loop to epoll, one line at a time"
---

<style>
details { background:#fafafa; border:1px solid #ddd; border-radius:6px; padding:0.3em 1.2em 1em; margin:1.2em 0; }
details[open] { padding-bottom:1.2em; }
summary { cursor:pointer; font-weight:600; padding:0.8em 0; color:#444; }
.big { background:#fff8e1; border:2px solid #f0c040; border-radius:8px; padding:1em 1.4em; margin:1.4em 0; font-size:1.05em; }
.before { background:#fff1f0; border-left:4px solid #e06666; padding:0.7em 1.1em; margin:1em 0; border-radius:0 4px 4px 0; }
.before p:first-child { margin-top:0; } .before p:last-child { margin-bottom:0; }
</style>

# The whole week in one paragraph

You already built almost everything `epoll` needs in Month 3: non-blocking sockets, the `Connection`, the Reading/Writing state machine, `handle_read`, `handle_write`. **Only one part of `run_poll_loop()` changes: how Pulse tells the kernel which sockets to watch.** Today Pulse hands the kernel the *whole* list on every round. With `epoll`, Pulse tells the kernel about each socket **once**, and after that only tells it about **changes**.

This doc goes through your `run_poll_loop()` piece by piece. For each piece: **what your code does today → what's wasteful about it → the `epoll` line that replaces it → why each field is there.** This week we only *learn* these lines in a small test program. Pulse itself changes in Week 2.

---

# Part 1 — Why change anything? (one number from Month 3)

In Month 3 Week 4, Experiment B, you held idle clients open and timed `/hello`:

| Idle clients connected | Pulse CPU for one `/hello` |
|---|---|
| 0 | 0.28 ms |
| 5,000 | **11.8 ms** (40× more) |

The 5,000 clients were doing **nothing**. So why did they make each request 40 times more expensive? Look at the first two steps of your loop ([event_loop_server.cpp:122](../../src/event_loop_server.cpp#L122)):

```cpp
fds.clear();                                                  // throw the list away
fds.push_back(pollfd{listen_fd, POLLIN, 0});                  // rebuild it: the door...
for (auto &[fd, conn] : connections_)                         // ...and EVERY client
    fds.push_back(pollfd{fd, conn.state == Writing ? POLLOUT : POLLIN, 0});

::poll(fds.data(), fds.size(), timeout_ms);                   // hand ALL of it to the kernel
```

Every round, all 5,001 entries go to the kernel, the kernel checks all 5,001 sockets, and then Pulse searches all 5,001 answers to find the one that's ready. And it happens **twice per `/hello`** (once for the door, once for the request).

<div class="big">
The problem in one sentence: <b><code>poll()</code> forgets the list after every call</b>, so Pulse has to send it again, and the kernel has to check all of it again, even though almost nothing changed since last time.
</div>

What *does* change between rounds? Only three things, and you already have a line of code for each:

| Something changes | Your Month 3 line |
|---|---|
| a new client arrives | `connections_.emplace(fd, Connection(...))` in `accept_new_clients()` ([line 387](../../src/event_loop_server.cpp#L387)) |
| a client goes Reading → Writing | `conn.state = ConnState::Writing;` in `start_response()` ([line 533](../../src/event_loop_server.cpp#L533)) |
| a client is finished | `connections_.erase(it)` in `remove_closed_connections()` ([line 304](../../src/event_loop_server.cpp#L304)) |

**`epoll`'s idea: tell the kernel at exactly those three lines, and nowhere else.**

<div class="analogy">
<b>The restaurant (from Month 3):</b> with <code>poll()</code>, every time the waiter checks in, they read out <b>all 5,000 table numbers</b> to the kitchen, and the kitchen checks every table. With <code>epoll</code>, each table gets a <b>call button</b> when it sits down. The waiter just looks at which buttons are lit. A new table means installing one button, and a table leaving means removing one. Nobody re-reads the full list.
</div>

---

# Part 2 — Your loop, rewritten piece by piece

## 2a. The list itself

<div class="before">
<b>Month 3:</b> <code>std::vector&lt;pollfd&gt; fds;</code>. The list lives <b>in Pulse's memory</b>, and Pulse rebuilds it every round.
</div>

```cpp
int epfd = epoll_create1(EPOLL_CLOEXEC);
```

- **What it does:** creates an empty list **inside the kernel**, and gives you back an fd to refer to it. From now on, "the list" is something the kernel keeps for you.
- **Why an fd?** It's how Linux names every kernel object you own: a socket is an fd, the door is an fd, and this list is an fd too. You close it with `close(epfd)`, just like a socket. (In Week 2 it gets an RAII class, like your `Socket` class, so it closes itself.)
- **Why `EPOLL_CLOEXEC`?** "Close this fd if the program ever starts another program with `exec()`." Pulse never does that, so it changes nothing for us. It's simply the safe default everyone uses.

## 2b. Adding a socket: the door, and each new client

<div class="before">
<b>Month 3:</b> <code>fds.push_back(pollfd{fd, POLLIN, 0});</code>, for the door and for every client, <b>every round</b>.
</div>

```cpp
epoll_event ev{};              // 1
ev.events  = EPOLLIN;          // 2
ev.data.fd = client_fd;        // 3
epoll_ctl(epfd, EPOLL_CTL_ADD, client_fd, &ev);   // 4
```

Line by line:

1. **`epoll_event ev{}`**: the `epoll` version of your `pollfd`. The `{}` sets everything to zero, so no field is left as garbage.
2. **`ev.events = EPOLLIN`**: *what to watch for*. Same meaning as `POLLIN` in your `pollfd{fd, POLLIN, 0}`: "tell me when there's something to read".
3. **`ev.data.fd = client_fd`**: *a note to yourself*. The kernel never reads this field. It keeps it and hands it back to you when this socket is ready. We store the fd so that, later, Pulse can do `connections_.find(fd)`, exactly as your loop does today.
4. **`epoll_ctl(epfd, EPOLL_CTL_ADD, client_fd, &ev)`**: "in list `epfd`, **add** `client_fd`, with these settings". The four arguments are *which list*, *what to do*, *which socket*, and *the settings*.

Compare the two structs field by field:

| `pollfd` (Month 3) | `epoll_event` (Month 4) | Why it's different |
|---|---|---|
| `fd` | (passed separately to `epoll_ctl`) | the kernel already knows which socket it is: you registered it |
| `events` | `events` | same job: what to watch for |
| `revents` (the answer) | (the answer comes back in `events`) | there's no separate answer field. In `epoll_wait`'s output, `events` holds what happened |
| — | `data` | new: your own note, handed back untouched |

**Where this goes in Pulse:** right after your `connections_.emplace(...)` in `accept_new_clients()`, once per client. And once for the door at startup. **Not** every round.

## 2c. Changing what to watch: Reading → Writing

<div class="before">
<b>Month 3:</b> <code>short events = (conn.state == ConnState::Writing) ? POLLOUT : POLLIN;</code>. This runs for <b>every</b> connection, <b>every</b> round, just in case one of them changed state.
</div>

```cpp
ev.events  = EPOLLOUT;
ev.data.fd = fd;
epoll_ctl(epfd, EPOLL_CTL_MOD, fd, &ev);    // MOD = "change the settings of a socket already in the list"
```

- **Why `MOD` and not `ADD` again?** The socket is already in the list. `ADD` would fail with the error `EEXIST` ("already exists"). Experiment A shows this.
- **Where this goes in Pulse:** right next to `conn.state = ConnState::Writing;` in `start_response()`. The state machine you wrote in Month 3 already tells you the exact moment.
- **The Month 3 rule still holds:** ask for writable **only while there's output to send**. A connected socket is almost always writable, so leaving `EPOLLOUT` switched on would wake Pulse over and over: the busy loop from Month 3 Week 3. The difference is that `poll()` rebuilt the list every round, so a mistake lasted one round. With `epoll`, a setting stays until **you** change it.

## 2d. Removing a socket

<div class="before">
<b>Month 3:</b> <code>connections_.erase(it)</code>. The socket closes, and it's simply missing from next round's rebuild.
</div>

```cpp
epoll_ctl(epfd, EPOLL_CTL_DEL, fd, nullptr);   // take it out of the kernel's list
// ...then close the fd (your Socket destructor does this in erase())
```

- **Why `nullptr`?** When removing, there are no settings to pass.
- **Why bother, if closing removes it anyway?** Closing usually does remove it. But calling `DEL` yourself, just before `erase`, makes "remove from the list, then close, exactly once" visible in the code. That's one of the spec's Week 2 rules. Experiment G checks what happens if you skip it.
- **Where this goes in Pulse:** in `remove_closed_connections()`, just before `connections_.erase(it)`.

## 2e. Waiting

<div class="before">
<b>Month 3:</b> <code>int ready = ::poll(fds.data(), fds.size(), timeout_ms);</code>
</div>

```cpp
epoll_event events[64];
int n = epoll_wait(epfd, events, 64, timeout_ms);
```

| Argument | Means | vs. your `poll()` call |
|---|---|---|
| `epfd` | which list to wait on | instead of passing the whole `fds` array |
| `events` | an **empty** array the kernel fills with the **ready** sockets only | `poll()` filled `revents` in **every** entry, ready or not |
| `64` | at most 64 ready sockets per call. If 100 are ready, you get 64 now and the rest on the next call | it isn't a limit on how many clients you can have |
| `timeout_ms` | same as before: `-1` = forever | unchanged, so your EMFILE "1 s while the door is paused" trick still works |

And the return value means the same as before, so your existing handling carries over:

| `n` | Means | Your Month 3 code already does |
|---|---|---|
| `> 0` | that many ready sockets, in `events[0 .. n-1]` | (step 3 below) |
| `0` | timeout | `door_paused_ = false; continue;` |
| `-1` + `EINTR` | a signal woke us, not an error | `continue;` |

## 2f. Finding the ready sockets

<div class="before">
<b>Month 3:</b> loop over <b>all</b> 5,001 entries and skip the ones with <code>revents == 0</code>.
</div>

```cpp
for (int i = 0; i < n; ++i) {                    // only the n ready ones
    int      fd   = events[i].data.fd;           // the note from 2b, line 3
    uint32_t what = events[i].events;            // what happened: EPOLLIN, EPOLLOUT, ...
    auto it = connections_.find(fd);             // same lookup as Month 3
    ...                                          // same handle_read / handle_write as Month 3
}
```

There's no `if (revents == 0) continue;` any more, because **every** entry you get back is ready. With 5,000 idle clients and one `/hello`, `n` is 1, not 5,001.

---

# Part 3 — The flags: almost a rename

Your Month 3 code already checks these. They just get new names:

| Month 3 | Month 4 | Means |
|---|---|---|
| `POLLIN` | `EPOLLIN` | something to read (on the door: a client is waiting) |
| `POLLOUT` | `EPOLLOUT` | room to write |
| `POLLERR` | `EPOLLERR` | an error on the socket. Always reported, even if you didn't ask |
| `POLLHUP` | `EPOLLHUP` | the connection is closed. Always reported |
| — | **`EPOLLRDHUP`** | **new:** "the client won't send any more". You only get it if you ask for it |

So your line

```cpp
if (was_reading && (revents & (POLLIN | POLLHUP | POLLERR)))  handle_read(conn);
```

becomes the same line with `E` in front of each flag.

**One thing to keep from Month 3:** a client can send a full request **and** close straight away. Then the hang-up flag and the data arrive together. Your loop already handles this correctly: a hang-up just sends the connection to `handle_read`, which reads everything until `read()` returns 0. Don't change that to "hang-up → close", or you'd throw away a good request. Experiment F checks which flags show up when a client closes.

---

# Part 4 — Level-triggered vs edge-triggered

This is the one new idea that has no Month 3 equivalent. It's a setting that answers: **"if I leave data unread, will you tell me again?"**

| | Level-triggered (the default) | Edge-triggered (`EPOLLET`) |
|---|---|---|
| Rule | keeps telling you **as long as** there's data | tells you **once, when new data arrives** |
| You read only part of the data | you're told again next round | **you're never told again** until the client sends more, so the connection can hang |
| Same as `poll()`? | **yes, exactly** | no |

<div class="analogy">
<b>A light vs a doorbell.</b> Level-triggered is a <b>light</b> that stays on while the table needs something. Edge-triggered is a <b>doorbell</b> that rings once. If you only half-serve the table and walk away, the doorbell won't ring again.
</div>

**Why this doesn't scare us:** your `handle_read` ([line 409](../../src/event_loop_server.cpp#L409)) already reads **until `EAGAIN`**:

```cpp
ssize_t n = ::read(conn.socket.fd(), chunk, sizeof(chunk));
...
continue;   // there may be more bytes waiting — keep reading until EAGAIN
...
break;      // EAGAIN: nothing more right now
```

And `accept_new_clients()` accepts until `EAGAIN` too. You wrote those loops in Month 3 Week 2, before `poll()` existed. Reading until `EAGAIN` is exactly what edge-triggered mode demands. Even so, **Week 2 uses level-triggered**, because it behaves exactly like your `poll()` loop, so nothing else has to change. Experiment E shows the difference.

---

# Part 5 — What does NOT change

| Month 3 piece | Still needed with `epoll`? | Why |
|---|---|---|
| `set_nonblocking(client.fd())` ([line 368](../../src/event_loop_server.cpp#L368)) | **yes** | "ready" means *some* bytes, not the whole request. A blocking `read()` could still wait for the rest and freeze everyone (Month 1's problem) |
| `Connection` with `input_buffer` / output buffer | yes | a request still arrives in pieces (`"GET /hel"`), and a response still leaves in pieces (`/big`) |
| Reading / Writing / Closed states | yes | now they also tell you **when** to call `epoll_ctl` (Part 2c) |
| `handle_read`, `handle_write`, the parser, the router | yes, unchanged | `epoll` only changes how Pulse *waits* |
| the EMFILE door pause | yes | it becomes a `MOD` of the door to "watch nothing" instead of `events = 0` in the rebuild |

<div class="big">
<b>Month 4 = Month 3, but the list of sockets lives in the kernel.</b> Three <code>epoll_ctl</code> calls go where your code already changes things (emplace, state = Writing, erase), and <code>epoll_wait</code> replaces <code>poll</code>.
</div>

---

# Part 6 — This week's experiments

A small standalone program, `Month4/Week1/epoll_basics.cpp`, outside Pulse (like Month 3 Week 1's socket experiments). It connects two TCP sockets on `127.0.0.1` and prints exactly what `epoll` reports. Write your guess before each one runs.

| Exp | What we try | Your guess | Which part of your future Pulse code it checks |
|---|---|---|---|
| A | `ADD` the same fd twice; `MOD`/`DEL` an fd that was never added | which fails, with what error? | that `ADD` happens exactly once per client (2b) |
| B | client sends `"hello"`, we wait | what flags come back? | the read path |
| C | client sends 2,000 bytes, we read only 100, wait again | reported again? | level-triggered = `poll()` behavior (Part 4) |
| D | turn on `EPOLLOUT` with nothing to send, wait 5 times | how many times reported? | why `EPOLLOUT` must be turned off (2c) |
| E | repeat C with `EPOLLET` | reported again? | why `handle_read` loops until `EAGAIN` |
| F | client closes: with nothing sent / after sending a request / with a reset | which flags? is the request still readable? | that hang-up still goes to `handle_read` (Part 3) |
| G | `DEL` an fd and send to it; `close()` an fd without `DEL` | still reported? | the cleanup order in `remove_closed_connections` (2d) |

---

# Part 7 — Concept check

1. Why did 5,000 *idle* clients make each `/hello` cost 40× more with `poll()`?
2. Which three lines in your Month 3 code are the moments where the kernel's list needs to change? Which `epoll_ctl` operation goes at each?
3. In `epoll_event`, what is `events` for and what is `data` for? Why does Pulse put the fd in `data`?
4. Why is there no `if (revents == 0) continue;` in the `epoll` loop?
5. Why must `EPOLLOUT` be turned off after the response is sent, and why is forgetting worse with `epoll` than with `poll()`?
6. Level-triggered vs edge-triggered in one sentence each. Which one is like your `poll()` loop?
7. Why do the sockets still need `set_nonblocking()`?
