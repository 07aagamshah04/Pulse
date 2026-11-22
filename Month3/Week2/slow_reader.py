#!/usr/bin/env python3
"""
MONTH 3 / WEEK 2 — Experiment D: partial writes.

Pulse question: when a response doesn't fit in the kernel's send buffer, does
the Connection remember what's left (bytes_written) and finish it later —
without the one thread getting stuck on this client? (Week 2 doc, Part 5)

  1. connect, send "GET /big" (a 16 MiB response), then DON'T READ for a while.
     The server's send buffer + our receive buffer fill up, and the server's
     write() starts returning EAGAIN. Watch Pulse's log.
  2. while this client is stuck, send a normal GET /hello on a SECOND
     connection and time it: is the server still serving other people?
  3. now read the whole /big response and check it: every byte arrived?

Usage:  python3 Month3/Week2/slow_reader.py [--port 8080] [--pause 5]
"""
import argparse
import socket
import time

BIG = 16 * 1024 * 1024
T0 = time.time()


def log(msg):
    print(f"[{time.time() - T0:6.2f} s] {msg}", flush=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8080)
    ap.add_argument("--pause", type=float, default=5.0, help="seconds to NOT read /big")
    a = ap.parse_args()

    big = socket.create_connection(("127.0.0.1", a.port))
    big.sendall(b"GET /big HTTP/1.1\r\nHost: localhost\r\n\r\n")
    log(f"sent GET /big ({BIG} byte body). NOT reading it for {a.pause} s ...")

    time.sleep(1)
    t = time.time()
    h = socket.create_connection(("127.0.0.1", a.port))
    h.settimeout(10)
    h.sendall(b"GET /hello HTTP/1.1\r\nHost: localhost\r\n\r\n")
    data = b""
    while True:
        chunk = h.recv(4096)
        if not chunk:
            break
        data += chunk
    h.close()
    body = data.partition(b"\r\n\r\n")[2].decode()
    log(f"meanwhile, a second client's GET /hello answered in {(time.time() - t) * 1000:.1f} ms: {body!r}")

    time.sleep(max(0, a.pause - 1))
    log("now reading the whole /big response ...")
    data = b""
    while True:
        chunk = big.recv(1 << 20)
        if not chunk:
            break
        data += chunk
    big.close()

    head, _, body = data.partition(b"\r\n\r\n")
    ok = len(body) == BIG and body.count(b"x") == BIG
    status = head.split(b"\r\n")[0].decode()
    log(f"received {len(data)} bytes total: status {status!r}, "
        f"body {len(body)} bytes -> {'PASS: every byte arrived' if ok else 'FAIL'}")


if __name__ == "__main__":
    main()
