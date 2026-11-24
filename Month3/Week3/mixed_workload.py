#!/usr/bin/env python3
"""
MONTH 3 / WEEK 3 — Experiment D: mixed workload.

Pulse question: with every kind of client at once, can any single connection
block the event loop? (Week 3 doc, Parts 6 and 7.)

All at the same time:
  - --idle    connections that connect and send NOTHING (default 200)
  - 5 fragmented clients: "GET /hea", 1 s pause, "lth HTTP/1.1..."  -> expect "OK"
  - 5 slow clients: a whole GET /hello, one byte every 0.05 s       -> expect "Hello from Pulse!"
  - 5 GET /slow requests (in event-loop mode /slow no longer sleeps)
  - meanwhile: 30 normal GET /hello requests, one after another, each timed

If any connection could block the loop, the timed /hello requests would show
it as a big "slowest" number.

Usage:  python3 Month3/Week3/mixed_workload.py [--port 8080] [--idle 200]
"""
import argparse
import socket
import threading
import time

T0 = time.time()
END = b" HTTP/1.1\r\nHost: localhost\r\n\r\n"


def log(msg):
    print(f"[{time.time() - T0:6.2f} s] {msg}", flush=True)


def read_body(s):
    data = b""
    while True:
        chunk = s.recv(65536)
        if not chunk:
            break
        data += chunk
    s.close()
    return data.partition(b"\r\n\r\n")[2]


def connect(port):
    s = socket.create_connection(("127.0.0.1", port))
    s.settimeout(30)
    return s


def fragmented(port, out, i):
    s = connect(port)
    s.sendall(b"GET /hea")
    time.sleep(1.0)
    s.sendall(b"lth" + END)
    out[i] = read_body(s) == b"OK"


def slow(port, out, i):
    s = connect(port)
    for b in b"GET /hello" + END:
        s.sendall(bytes([b]))
        time.sleep(0.05)
    out[i] = read_body(s) == b"Hello from Pulse!"


def slow_route(port, out, i):
    s = connect(port)
    s.sendall(b"GET /slow" + END)
    out[i] = len(read_body(s)) > 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8080)
    ap.add_argument("--idle", type=int, default=200)
    a = ap.parse_args()

    idle = [connect(a.port) for _ in range(a.idle)]
    log(f"{a.idle} idle connections open (sending nothing)")

    groups = {"fragmented": fragmented, "slow (byte by byte)": slow, "GET /slow": slow_route}
    results = {name: [False] * 5 for name in groups}
    threads = []
    for name, fn in groups.items():
        for i in range(5):
            t = threading.Thread(target=fn, args=(a.port, results[name], i))
            t.start()
            threads.append(t)
    log("started 5 fragmented + 5 byte-by-byte + 5 GET /slow clients")

    times = []
    for _ in range(30):
        t = time.time()
        s = connect(a.port)
        s.sendall(b"GET /hello" + END)
        ok = read_body(s) == b"Hello from Pulse!"
        times.append((time.time() - t) * 1000)
        if not ok:
            log("a normal /hello got a WRONG response")
        time.sleep(0.05)

    for t in threads:
        t.join()
    for s in idle:
        s.close()

    times.sort()
    for name, r in results.items():
        log(f"  {name:<20} {sum(r)} / 5 correct")
    log(f"30 normal GET /hello during all this: typical {times[15]:.1f} ms, slowest {times[-1]:.1f} ms")
    log(f"{a.idle} idle connections closed")


if __name__ == "__main__":
    main()
