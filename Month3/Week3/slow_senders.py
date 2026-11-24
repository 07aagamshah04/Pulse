#!/usr/bin/env python3
"""
MONTH 3 / WEEK 3 — Experiment C: slow requests.

Pulse question: when several clients send their requests VERY slowly
(one byte at a time), do other clients keep making progress? (Week 3 doc,
Parts 5 and 6.)

  - N slow clients each send "GET /hello HTTP/1.1\r\nHost: localhost\r\n\r\n"
    ONE BYTE every --gap seconds (about 4 s per request by default),
    all at the same time.
  - Meanwhile, a fast client sends a normal GET /health every 0.2 s and times
    each one.

Every slow byte makes poll() wake Pulse for that one connection: read 1 byte,
parser says Incomplete, back to sleep. If the loop were ever stuck on a slow
client, the fast requests' times would jump.

Usage:  python3 Month3/Week3/slow_senders.py [--port 8080] [--clients 5] [--gap 0.1]
"""
import argparse
import socket
import threading
import time

T0 = time.time()
REQ = b"GET /hello HTTP/1.1\r\nHost: localhost\r\n\r\n"


def log(msg):
    print(f"[{time.time() - T0:6.2f} s] {msg}", flush=True)


def read_all(s):
    data = b""
    while True:
        chunk = s.recv(65536)
        if not chunk:
            return data
        data += chunk


def slow_client(i, port, gap, results):
    s = socket.create_connection(("127.0.0.1", port))
    s.settimeout(30)
    for b in REQ:
        s.sendall(bytes([b]))
        time.sleep(gap)
    body = read_all(s).partition(b"\r\n\r\n")[2]
    s.close()
    results[i] = body == b"Hello from Pulse!"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8080)
    ap.add_argument("--clients", type=int, default=5)
    ap.add_argument("--gap", type=float, default=0.1, help="seconds between bytes")
    a = ap.parse_args()

    results = [False] * a.clients
    threads = [threading.Thread(target=slow_client, args=(i, a.port, a.gap, results)) for i in range(a.clients)]
    for t in threads:
        t.start()
    log(f"{a.clients} slow clients started: {len(REQ)} bytes each, one byte every {a.gap} s "
        f"(~{len(REQ) * a.gap:.1f} s per request)")

    fast_ms = []
    while any(t.is_alive() for t in threads):
        t = time.time()
        s = socket.create_connection(("127.0.0.1", a.port))
        s.settimeout(10)
        s.sendall(b"GET /health HTTP/1.1\r\nHost: localhost\r\n\r\n")
        ok = read_all(s).endswith(b"OK")
        s.close()
        fast_ms.append((time.time() - t) * 1000)
        if not ok:
            log("fast client got a WRONG response")
        time.sleep(0.2)

    for t in threads:
        t.join()

    fast_ms.sort()
    log(f"slow clients: {sum(results)} / {a.clients} got 'Hello from Pulse!'")
    log(f"fast /health requests while they trickled in: {len(fast_ms)} requests, "
        f"typical {fast_ms[len(fast_ms) // 2]:.1f} ms, slowest {fast_ms[-1]:.1f} ms")


if __name__ == "__main__":
    main()
