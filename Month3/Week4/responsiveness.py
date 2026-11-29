#!/usr/bin/env python3
"""
MONTH 3 / WEEK 4 — Experiment B: responsiveness with many idle clients.

Pulse question: Week 4 doc, Part 4 says every poll() round looks at EVERY
connection, even when only one is active. So: does a /hello get slower, and
does Pulse spend more CPU per request, when thousands of idle clients are
connected? Month 2 vs Month 3.

For each N in --idle:
  1. open N connections that send nothing (like hold_connections.py),
  2. send --requests normal GET /hello requests, ONE AT A TIME, timing each,
  3. read Pulse's CPU time (/proc/<pid>/stat utime+stime) before and after,
  4. close the N idle connections.

Prints per N: typical (p50), p99 and slowest time per request, and Pulse's
CPU time per request in microseconds.

Usage (Pulse running, log to /dev/null):
    python3 Month3/Week4/responsiveness.py [--port 8080] [--idle 0 1000 2000 5000] [--requests 3000]
"""
import argparse
import os
import socket
import subprocess
import sys
import time

TICK = os.sysconf("SC_CLK_TCK")
REQ = b"GET /hello HTTP/1.1\r\nHost: localhost\r\n\r\n"


def pulse_pid():
    out = subprocess.run(["pgrep", "-x", "pulse"], capture_output=True, text=True).stdout.split()
    if len(out) != 1:
        sys.exit(f"need exactly one running 'pulse' (found: {out or 'none'})")
    return int(out[0])


def cpu_seconds(pid):
    """(user, kernel) CPU seconds: user = Pulse's own code, kernel = syscalls like poll()."""
    with open(f"/proc/{pid}/stat") as f:
        fields = f.read().rsplit(")", 1)[1].split()
    return int(fields[11]) / TICK, int(fields[12]) / TICK


def threads(pid):
    with open(f"/proc/{pid}/status") as f:
        for line in f:
            if line.startswith("Threads:"):
                return int(line.split()[1])


def one_request(port):
    s = socket.create_connection(("127.0.0.1", port))
    s.sendall(REQ)
    data = b""
    while True:
        chunk = s.recv(4096)
        if not chunk:
            break
        data += chunk
    s.close()
    return data.endswith(b"Hello from Pulse!")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8080)
    ap.add_argument("--idle", type=int, nargs="+", default=[0, 1000, 2000, 5000])
    ap.add_argument("--requests", type=int, default=3000)
    a = ap.parse_args()
    if max(a.idle) > 8000:
        sys.exit("refusing more than 8000 idle connections (ulimit -n is 10240)")

    pid = pulse_pid()
    print(f"Pulse PID {pid}, port {a.port}, {a.requests} sequential GET /hello per row\n")
    print(f"{'idle':>6} {'threads':>8} {'p50 ms':>8} {'p99 ms':>8} {'max ms':>8} {'req/s':>8} "
          f"{'Pulse CPU per request (user = our code, kernel = syscalls)':>40} {'wrong':>6}")

    for n in a.idle:
        idle = [socket.create_connection(("127.0.0.1", a.port)) for _ in range(n)]
        time.sleep(1.0)  # let Pulse accept them all and settle
        thr = threads(pid)

        for _ in range(200):  # warm-up, not timed
            one_request(a.port)

        times, wrong = [], 0
        c0, t0 = cpu_seconds(pid), time.perf_counter()
        for _ in range(a.requests):
            t = time.perf_counter()
            if not one_request(a.port):
                wrong += 1
            times.append((time.perf_counter() - t) * 1000)
        elapsed, c1 = time.perf_counter() - t0, cpu_seconds(pid)

        for s in idle:
            s.close()
        times.sort()
        p = lambda q: times[min(len(times) - 1, int(q * len(times)))]
        user_us = (c1[0] - c0[0]) / a.requests * 1e6
        kern_us = (c1[1] - c0[1]) / a.requests * 1e6
        print(f"{n:>6} {thr:>8} {p(0.50):>8.3f} {p(0.99):>8.3f} {times[-1]:>8.2f} "
              f"{a.requests / elapsed:>8.0f} {user_us + kern_us:>9.0f} us = {user_us:>5.0f} user + {kern_us:>5.0f} kernel"
              f" {wrong:>6}", flush=True)
        time.sleep(2.0)  # let Pulse close the idle ones before the next row


if __name__ == "__main__":
    main()
