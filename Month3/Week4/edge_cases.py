#!/usr/bin/env python3
"""
MONTH 3 / WEEK 4 — Experiment D (part 2): disconnects and malformed requests.

Pulse question: when a client misbehaves (vanishes at any moment, or sends
garbage), does Pulse's event loop clean up correctly and keep serving everyone
else? (Week 4 doc, Parts 5a and 5b.)

For every case:
  1. do the bad thing,
  2. check Pulse's answer (if one is expected),
  3. check a normal GET /hello still works right after,
and at the very end: Pulse is still alive and its open-fd count is back to
where it started (no leaked connections).

Usage (Pulse running in loop mode, any log destination):
    python3 Month3/Week4/edge_cases.py [--port 8080]
"""
import argparse
import os
import socket
import struct
import subprocess
import sys
import time

END = b"\r\n\r\n"


def pulse_pid():
    out = subprocess.run(["pgrep", "-x", "pulse"], capture_output=True, text=True).stdout.split()
    if len(out) != 1:
        sys.exit(f"need exactly one running 'pulse' (found: {out or 'none'})")
    return int(out[0])


def open_fds(pid):
    return len(os.listdir(f"/proc/{pid}/fd"))


def connect(port):
    s = socket.create_connection(("127.0.0.1", port))
    s.settimeout(10)
    return s


def read_all(s):
    data = b""
    while True:
        try:
            chunk = s.recv(65536)
        except ConnectionResetError:
            break
        if not chunk:
            break
        data += chunk
    s.close()
    return data


def status_of(raw):
    first = raw.split(b"\r\n", 1)[0].decode(errors="replace")
    return first or "(no response)"


def hello_ok(port):
    s = connect(port)
    s.sendall(b"GET /hello HTTP/1.1\r\nHost: x" + END)
    return read_all(s).endswith(b"Hello from Pulse!")


# ---------------------------------------------------------------- the cases
# Each returns (what Pulse answered / did, passed?)

def gone_before_sending(port):
    s = connect(port)
    s.close()
    return "client closed with 0 bytes sent", True


def gone_mid_request(port):
    s = connect(port)
    s.sendall(b"GET /hel")
    time.sleep(0.2)
    s.close()
    return "client closed after 'GET /hel'", True


def gone_mid_big_close(port):
    """Read 64 KB of the 16 MiB /big, then close normally."""
    s = connect(port)
    s.sendall(b"GET /big HTTP/1.1\r\nHost: x" + END)
    got = 0
    while got < 65536:
        got += len(s.recv(65536))
    s.close()
    return f"client read {got} bytes of /big, then close()", True


def gone_mid_big_reset(port):
    """Same, but abort the connection with a TCP RST (SO_LINGER 0)."""
    s = connect(port)
    s.sendall(b"GET /big HTTP/1.1\r\nHost: x" + END)
    got = 0
    while got < 65536:
        got += len(s.recv(65536))
    s.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
    s.close()
    return f"client read {got} bytes of /big, then RST", True


def expect(request, want):
    def case(port):
        s = connect(port)
        s.sendall(request)
        st = status_of(read_all(s))
        return st, want in st
    return case


def too_large(port):
    """1.1 MiB of header bytes and never a blank line: over kMaxRequestSize."""
    s = connect(port)
    s.sendall(b"GET /hello HTTP/1.1\r\n")
    try:
        s.sendall(b"X-Filler: " + b"a" * (1100 * 1024) + b"\r\n")
    except (BrokenPipeError, ConnectionResetError):
        pass  # Pulse may answer and close before it has read everything
    st = status_of(read_all(s))
    return st, "400" in st


CASES = [
    ("disconnect before sending anything", gone_before_sending),
    ("disconnect mid-request ('GET /hel')", gone_mid_request),
    ("disconnect mid-response (/big, close)", gone_mid_big_close),
    ("disconnect mid-response (/big, RST)", gone_mid_big_reset),
    ("garbage: 'HELLO'", expect(b"HELLO" + END, "400")),
    ("bad version: 'GET /hello FTP/1.0'", expect(b"GET /hello FTP/1.0" + END, "400")),
    ("header line without ':'", expect(b"GET /hello HTTP/1.1\r\nNoColonHere" + END, "400")),
    ("Content-Length: abc", expect(b"POST /echo HTTP/1.1\r\nContent-Length: abc" + END, "400")),
    ("request > 1 MiB, never finished", too_large),
    ("unknown path: GET /nope", expect(b"GET /nope HTTP/1.1\r\nHost: x" + END, "404")),
    ("wrong method: DELETE /hello", expect(b"DELETE /hello HTTP/1.1\r\nHost: x" + END, "405")),
]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8080)
    a = ap.parse_args()

    pid = pulse_pid()
    before = open_fds(pid)
    print(f"Pulse PID {pid}, open fds before: {before}\n")
    print(f"{'case':<42} {'Pulse answered / did':<44} {'ok':<4} /hello after")

    passed = 0
    for name, fn in CASES:
        what, ok = fn(a.port)
        time.sleep(0.3)  # give the loop a moment to notice and clean up
        after_ok = hello_ok(a.port)
        good = ok and after_ok
        passed += good
        print(f"{name:<42} {what:<44} {'yes' if ok else 'NO':<4} {'OK' if after_ok else 'FAILED'}")

    time.sleep(0.5)
    alive = os.path.exists(f"/proc/{pid}")
    after = open_fds(pid) if alive else -1
    print(f"\n{passed} / {len(CASES)} cases passed")
    print(f"Pulse still alive: {'yes' if alive else 'NO'}   open fds after: {after} (before: {before})"
          f"  -> {'no leak' if after == before else 'LEAK?'}")


if __name__ == "__main__":
    main()
