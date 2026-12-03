#!/usr/bin/env python3
"""Flood the PLC's network servers, and watch the controller meanwhile.

    python3 tools/flood.py IP SECONDS [DELAY]

After DELAY seconds, 4 HTTP clients (GET /api/state) and 4 Modbus TCP clients
(FC4, all 33 input registers) ask as fast as the PLC answers, for SECONDS.
Throughout, the real controller's per-scan intervals are read from the HMI
(/api/jitter, which keeps the last 41 s) every 2 s, so none are missed.
Prints the request counts and the controller's interval deviation.
"""
import json
import socket
import struct
import sys
import threading
import time
import urllib.request

ip, secs = sys.argv[1], float(sys.argv[2])
delay = float(sys.argv[3]) if len(sys.argv) > 3 else 0.0
counts = {"http": 0, "modbus": 0, "errors": 0}
lock = threading.Lock()


def count(kind, n=1):
    with lock:
        counts[kind] += n


def http_client(end):
    while time.time() < end:
        try:
            urllib.request.urlopen(f"http://{ip}:8080/api/state", timeout=3).read()
            count("http")
        except OSError:
            count("errors")


def modbus_client(end):
    s = socket.create_connection((ip, 502), timeout=3)
    tid = 0
    while time.time() < end:
        tid = (tid + 1) & 0xffff
        s.sendall(struct.pack(">HHHBBHH", tid, 0, 6, 1, 4, 0, 33))
        left = 9 + 2 * 33
        while left:
            chunk = s.recv(left)
            if not chunk:
                raise OSError("Modbus server closed the connection")
            left -= len(chunk)
        count("modbus")
    s.close()


def jitter_since(since):
    j = json.load(urllib.request.urlopen(f"http://{ip}:8080/api/jitter?since={since}", timeout=3))
    return j["next"], j["us"]


# Start the watch at the current end of the ring.
since, _ = jitter_since(1 << 62)
t0 = time.time()
end = t0 + delay + secs
time.sleep(delay)
workers = [threading.Thread(target=f, args=(end,), daemon=True)
           for f in [http_client] * 4 + [modbus_client] * 4]
for w in workers:
    w.start()

intervals = []
while True:
    since, us = jitter_since(since)
    intervals += us
    if time.time() >= end:
        break
    time.sleep(2)
for w in workers:
    w.join()

print(f"floods: {secs:.0f} s, HTTP {counts['http']} requests ({counts['http'] / secs:.0f}/s), "
      f"Modbus {counts['modbus']} requests ({counts['modbus'] / secs:.0f}/s), "
      f"4 clients each, {counts['errors']} errors")
if intervals:
    late = sum(1 for u in intervals if u > 1000)
    print(f"controller (plc-scan with I/O, FIFO 50), whole test: {len(intervals)} scans, interval deviation "
          f"{min(intervals):+.1f} .. {max(intervals):+.1f} us, late (> 1 ms): {late}")
