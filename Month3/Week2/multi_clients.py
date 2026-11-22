#!/usr/bin/env python3
"""
MONTH 3 / WEEK 2 — Experiment C: many clients, each at a different stage.

Pulse question: with ONE thread, does every Connection keep its OWN progress,
without mixing clients up? (Week 2 doc, Parts 2-4)

Opens, all at once:
  - 3 SILENT clients    connect, send nothing (for now)
  - 3 HALF clients      send only "GET /hea"            (the rest comes later)
  - 3 COMPLETE clients  send a full "GET /hello" request

Then:
  1. reads the COMPLETE clients' responses  -> expect "Hello from Pulse!"
     (while the silent + half ones are still hanging)
  2. the HALF clients send the rest: "lth HTTP/1.1..." -> /health -> expect "OK"
     (if input_buffer kept "GET /hea", the server sees GET /health)
  3. the SILENT clients finally send "GET /stats"      -> expect the stats text

Different paths per group on purpose: if the server mixed up two clients'
buffers, a client would get the WRONG body (or a 400/404), and you'd see it.

Usage:  python3 Month3/Week2/multi_clients.py [--port 8080] [--wait 2]
"""
import argparse
import socket
import time

T0 = time.time()


def log(msg):
    print(f"[{time.time() - T0:6.2f} s] {msg}", flush=True)


def connect(port):
    s = socket.create_connection(("127.0.0.1", port))
    s.settimeout(5)
    return s


def read_response(s):
    """Read until the server closes (Pulse sends Connection: close)."""
    data = b""
    while True:
        chunk = s.recv(65536)
        if not chunk:
            break
        data += chunk
    s.close()
    head, _, body = data.partition(b"\r\n\r\n")
    status = head.split(b"\r\n")[0].decode() if head else "(no response)"
    return status, body.decode(errors="replace")


def check(label, expected_body_start, status, body):
    ok = status.startswith("HTTP/1.1 200") and body.startswith(expected_body_start)
    first = body.splitlines()[0] if body else ""
    log(f"  {label:<11} -> {status:<16} body: {first!r:<22} {'PASS' if ok else 'FAIL (expected ' + repr(expected_body_start) + ')'}")
    return ok


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8080)
    ap.add_argument("--wait", type=float, default=2.0, help="seconds between the steps")
    a = ap.parse_args()

    req_end = b" HTTP/1.1\r\nHost: localhost\r\n\r\n"

    silent = [connect(a.port) for _ in range(3)]
    half = [connect(a.port) for _ in range(3)]
    complete = [connect(a.port) for _ in range(3)]
    log("opened 9 connections: 3 silent, 3 half, 3 complete")

    for s in half:
        s.sendall(b"GET /hea")
    for s in complete:
        s.sendall(b"GET /hello" + req_end)
    log('half clients sent "GET /hea"; complete clients sent a full GET /hello')

    results = []
    log("STEP 1: reading the 3 complete clients (silent + half are still hanging):")
    for i, s in enumerate(complete):
        results.append(check(f"complete #{i+1}", "Hello from Pulse!", *read_response(s)))

    time.sleep(a.wait)
    log('STEP 2: half clients now send the rest: "lth HTTP/1.1 ..." (-> GET /health)')
    for s in half:
        s.sendall(b"lth" + req_end)
    for i, s in enumerate(half):
        results.append(check(f"half #{i+1}", "OK", *read_response(s)))

    time.sleep(a.wait)
    log("STEP 3: silent clients finally send GET /stats:")
    for s in silent:
        s.sendall(b"GET /stats" + req_end)
    for i, s in enumerate(silent):
        results.append(check(f"silent #{i+1}", "stats_mode", *read_response(s)))

    log(f"RESULT: {sum(results)} / {len(results)} clients got the right response")


if __name__ == "__main__":
    main()
