#!/usr/bin/env python3
"""Read a QNX kernel trace of the load test and show who got the CPU.

    traceprinter -f load.kev > load.txt
    python3 tools/trace-report.py load.txt

For every plc-scan in the trace it reports, from the kernel's own events:
  wakes          how often its thread became ready (the timer pulse arrived;
                 the controller also wakes when plc-iomgr replies)
  ready->running how long it then waited for a CPU (THREADY -> THRUNNING)
  took CPU from  which process was running on that CPU before it (past
                 procnto's own threads, which deliver the pulse)
and, from the markers plc-scan writes itself (trace_logi, see scan/main.c),
the deviation of each wake-up from the 10 ms period and the scan time.

A scan at FIFO 50 should get the CPU within microseconds, taking it from the
CPU hogs (plc-load) at priority 10; the same program at priority 10 has to
queue behind them.
"""
import re
import sys
from collections import defaultdict

EV = re.compile(r"^t:0x([0-9a-f]+) CPU:(\d+) (\S+)\s+:(\S+)\s*(.*)$")
KV = re.compile(r"(\w+):(\S+)")


def signed32(x):
    return x - (1 << 32) if x & 0x80000000 else x


def main(path):
    cps = None
    names = {}              # pid -> program name
    running = {}            # cpu -> (pid, tid, prio)
    last_user = {}          # cpu -> pid of the last thread that was not procnto's (pid 1)
    ready_at = {}           # (pid, tid) -> time it became ready
    stats = defaultdict(lambda: {"prio": set(), "wakes": 0, "lat": [], "took": defaultdict(int),
                                 "dev": [], "exec": []})
    pending_name = None
    t_first = t_last = None

    with open(path, errors="replace") as f:
        for line in f:
            if line.startswith("       TRACE_CYCLES_PER_SEC::") or "TRACE_CYCLES_PER_SEC::" in line:
                cps = int(line.split("::")[1])
                continue
            m = EV.match(line)
            if not m:
                # Continuation lines of PROCCREATE_NAME: pid:, name:
                if pending_name is not None:
                    kv = dict(KV.findall(line))
                    if "pid" in kv:
                        pending_name = int(kv["pid"])
                    if "name" in kv and pending_name:
                        names[pending_name] = kv["name"].rsplit("/", 1)[-1]
                        pending_name = None
                continue
            t = int(m.group(1), 16)
            cpu = int(m.group(2))
            cls, ev, rest = m.group(3), m.group(4), m.group(5)
            t_first = t if t_first is None else t_first
            t_last = t
            pending_name = 0 if ev == "PROCCREATE_NAME" else None
            if cls == "THREAD" and ev in ("THREADY", "THRUNNING"):
                kv = dict(KV.findall(rest))
                pid, tid, prio = int(kv["pid"]), int(kv["tid"]), int(kv["priority"])
                if ev == "THREADY":
                    ready_at[(pid, tid)] = t
                else:
                    # The thread it displaced: procnto's own threads (timer
                    # interrupt, pulse delivery) run in between, so look past them.
                    prev = last_user.get(cpu)
                    running[cpu] = (pid, tid, prio)
                    if pid != 1:
                        last_user[cpu] = pid
                    if names.get(pid) == "plc-scan":
                        s = stats[pid]
                        s["prio"].add(prio)
                        if (pid, tid) in ready_at:
                            s["wakes"] += 1
                            s["lat"].append(t - ready_at.pop((pid, tid)))
                            s["took"][names.get(prev, str(prev)) if prev and prev != pid else "an idle CPU"] += 1
            elif cls == "USREVENT":
                kv = dict(KV.findall(rest.replace(",", " ")))
                who = running.get(cpu)
                if who is None or "d1" not in kv:
                    continue
                d1 = int(kv["d1"], 16)
                if ev == "EVENT:0":
                    stats[who[0]]["dev"].append(signed32(d1))
                elif ev == "EVENT:1":
                    stats[who[0]]["exec"].append(d1)

    if cps is None or t_first is None:
        sys.exit("no trace events: is this traceprinter output?")
    us = lambda cycles: cycles * 1e6 / cps
    print(f"trace: {us(t_last - t_first) / 1e6:.2f} s, {len(names)} processes")
    for pid, s in sorted(stats.items(), key=lambda kv: -max(kv[1]["prio"] or {0})):
        if names.get(pid) != "plc-scan" or not s["wakes"]:
            continue
        lat = sorted(us(x) for x in s["lat"])
        took = ", ".join(f"{n} {c}x" for n, c in sorted(s["took"].items(), key=lambda kv: -kv[1]))
        print(f"\nplc-scan pid {pid}, priority {'/'.join(map(str, sorted(s['prio'])))}:")
        print(f"  wakes {s['wakes']}; ready->running avg {sum(lat) / len(lat):.1f} us, "
              f"99% {lat[int(len(lat) * 0.99) - 1 if len(lat) > 1 else 0]:.1f} us, max {lat[-1]:.1f} us")
        print(f"  took the CPU from: {took}")
        if s["dev"]:
            dev = [d / 1000 for d in s["dev"][1:]] or [0]
            ex = [e / 1000 for e in s["exec"]] or [0]
            print(f"  markers: wake-up deviation {min(dev):+.1f} .. {max(dev):+.1f} us, "
                  f"scan time max {max(ex):.1f} us ({len(s['dev'])} scans)")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    main(sys.argv[1])
