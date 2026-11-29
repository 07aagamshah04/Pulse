#!/usr/bin/env python3
"""
MONTH 3 / WEEK 4 — Experiment D (part 1): the EMFILE trap (Week 4 doc, Part 5c).

Pulse question: when Pulse runs out of file descriptors, does poll() keep
waking it up for the door it can't use — the busy loop all over again?

Start Pulse with a SMALL fd limit, so the trap is easy to hit:
    (ulimit -n 64; exec ./build/pulse 8080 loop > /tmp/pulse.log 2>&1) &

Then this script:
  phase 0  baseline: nothing connected
  phase 1  opens --conns idle connections (more than Pulse's limit), so some
           can't be accept()ed and wait in the listen queue -> EMFILE
  phase 2  closes 10 of them (frees 10 fds) — does Pulse take more from the queue?
  phase 3  closes all of them
and in each phase measures, over 3 s:
  CPU%         Pulse's CPU (utime+stime from /proc/<pid>/stat)
  sleeps/s     voluntary context switches per second = how often Pulse went to
               sleep (in poll). A busy loop never sleeps: ~0. A sleeping loop: low.
  state        R (running) / S (sleeping) and where (/proc/<pid>/wchan)
  fds          Pulse's open fds

Usage:  python3 Month3/Week4/emfile_trap.py [--port 8080] [--conns 80]
"""
import argparse
import os
import socket
import subprocess
import sys
import time

TICK = os.sysconf("SC_CLK_TCK")


def pulse_pid():
    out = subprocess.run(["pgrep", "-x", "pulse"], capture_output=True, text=True).stdout.split()
    if len(out) != 1:
        sys.exit(f"need exactly one running 'pulse' (found: {out or 'none'})")
    return int(out[0])


def cpu(pid):
    with open(f"/proc/{pid}/stat") as f:
        fields = f.read().rsplit(")", 1)[1].split()
    return (int(fields[11]) + int(fields[12])) / TICK, fields[0]


def vol_switches(pid):
    with open(f"/proc/{pid}/status") as f:
        for line in f:
            if line.startswith("voluntary_ctxt_switches"):
                return int(line.split()[1])


def wchan(pid):
    with open(f"/proc/{pid}/wchan") as f:
        return f.read().strip() or "-"


def fd_limit(pid):
    with open(f"/proc/{pid}/limits") as f:
        for line in f:
            if line.startswith("Max open files"):
                return int(line.split()[3])


def measure(pid, label, seconds=3.0):
    c0, _ = cpu(pid)
    v0 = vol_switches(pid)
    states = set()
    t_end = time.time() + seconds
    while time.time() < t_end:
        _, st = cpu(pid)
        states.add(f"{st} {wchan(pid)}")
        time.sleep(0.25)
    c1, _ = cpu(pid)
    v1 = vol_switches(pid)
    fds = len(os.listdir(f"/proc/{pid}/fd"))
    print(f"{label:<44} {100 * (c1 - c0) / seconds:>6.1f}% {(v1 - v0) / seconds:>9.1f}  "
          f"{fds:>4}   {', '.join(sorted(states))}", flush=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8080)
    ap.add_argument("--conns", type=int, default=80)
    a = ap.parse_args()

    pid = pulse_pid()
    print(f"Pulse PID {pid}, its fd limit (ulimit -n): {fd_limit(pid)}\n")
    print(f"{'phase':<44} {'CPU':>7} {'sleeps/s':>9}  {'fds':>4}   state seen (R/S + wchan)")

    measure(pid, "0. nothing connected")

    conns = [socket.create_connection(("127.0.0.1", a.port)) for _ in range(a.conns)]
    time.sleep(1.0)
    measure(pid, f"1. {a.conns} idle clients (over the limit)")

    for s in conns[:10]:
        s.close()
    conns = conns[10:]
    time.sleep(1.0)
    measure(pid, "2. 10 of them closed (10 fds freed)")

    for s in conns:
        s.close()
    time.sleep(1.5)
    measure(pid, "3. all closed")

    s = socket.create_connection(("127.0.0.1", a.port))
    s.settimeout(5)
    s.sendall(b"GET /hello HTTP/1.1\r\nHost: x\r\n\r\n")
    data = b""
    while True:
        chunk = s.recv(4096)
        if not chunk:
            break
        data += chunk
    print(f"\nafterwards, GET /hello -> {'Hello from Pulse!' if data.endswith(b'Hello from Pulse!') else 'WRONG'}")


if __name__ == "__main__":
    main()
