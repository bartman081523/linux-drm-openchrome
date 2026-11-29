#!/usr/bin/env python3
"""netconsole_listen.py — receive kernel console over UDP and log it.

Why a dedicated listener instead of `nc`: the kernel sends one datagram per
printk line, arbitrarily spaced, and during a hang the stream simply stops.
This writes every datagram immediately and flushes, so the last line on disk is
the last line the kernel produced — which is the whole point when the machine
wedges mid-printk.

Why one datagram per line and not a byte stream: netconsole has no framing. If
the receiver buffers, a hang in the middle of a burst leaves the tail sitting in
a socket buffer instead of on disk, which is exactly the evidence we need.

Usage: netconsole_listen.py <bind_addr> <port> <outfile>
"""
import socket
import sys
import time

BIND = sys.argv[1] if len(sys.argv) > 1 else "0.0.0.0"
PORT = int(sys.argv[2]) if len(sys.argv) > 2 else 6666
OUT = sys.argv[3] if len(sys.argv) > 3 else "/tmp/netconsole.log"

s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
# A generous receive buffer: a panic floods several hundred lines at once and
# dropping any of them defeats the purpose.
try:
    s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4 << 20)
except OSError:
    pass
s.bind((BIND, PORT))

with open(OUT, "a", buffering=1) as f:
    f.write(f"\n=== listener start {time.strftime('%Y-%m-%d %H:%M:%S')} on {BIND}:{PORT} ===\n")
    f.flush()
    while True:
        try:
            data, addr = s.recvfrom(65535)
        except KeyboardInterrupt:
            break
        except OSError:
            # A transient error must not kill the collector: the moment it dies
            # is the moment the machine hangs.
            time.sleep(0.05)
            continue
        line = data.decode("utf-8", "replace").rstrip("\n")
        stamp = time.strftime("%H:%M:%S")
        f.write(f"[{stamp}] {addr[0]}: {line}\n")
        f.flush()
        print(f"[{stamp}] {line}", flush=True)
