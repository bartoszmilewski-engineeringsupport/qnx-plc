#!/bin/sh
# Load test, on the target as root: does the scan keep its 10 ms under load?
#   sh load.sh [seconds]    (default 20; tools/load-test.sh runs it with floods)
#
# Two measuring copies of plc-scan (no I/O, so the running controller is not
# touched) run side by side, the same binary at two priorities:
#   FIFO 50   the priority the real controller runs at
#   10        the normal priority every other program gets
# in three phases of the given length:
#   idle    nothing else to do
#   load    plc-load spins 4 threads per CPU at normal priority (the HMI and
#           Modbus servers run at that priority too)
#   trace   the same load, with a 2 s kernel trace in the middle; tracing
#           costs time itself, so the load phase gives the clean numbers
# The real controller keeps running throughout; its own per-scan intervals
# are on the HMI (/api/jitter).
#
# Output: the jitter summary of each run, and the trace in /tmp/load.kev
# (read it on the host with traceprinter and tools/trace-report.py).
set -u
# This script and tracelogger run at 20: above the hogs, or they are starved
# and the steps drift by seconds; below the PLC (50).
if [ -z "${LOAD_SH_PRIO:-}" ]; then
    export LOAD_SH_PRIO=20
    exec on -p 20 sh "$0" "$@"
fi
secs=${1:-20}
case "$secs" in
    ''|*[!0-9]*|0) echo "usage: sh load.sh [seconds per phase, 1 or more]"; exit 1 ;;
esac
scans=$((secs * 100))
scan=$(command -v plc-scan || echo ./plc-scan)
load=$(command -v plc-load || echo ./plc-load)

measure() {   # $1 = phase name
    "$scan" -i none -l mirror -P 50 -n "$scans" -r 3600 >/tmp/load-50.txt 2>&1 &
    p50=$!
    "$scan" -i none -l mirror -P 10 -n "$scans" -r 3600 >/tmp/load-10.txt 2>&1 &
    p10=$!
    if [ "$1" = trace ]; then
        sleep $((secs / 2))
        tracelogger -s 2 -w -f /tmp/load.kev >/dev/null 2>&1
    fi
    wait $p50 $p10
    echo "$1, priority FIFO 50: $(grep '^total:' /tmp/load-50.txt | sed 's/^total: //')"
    echo "$1, priority 10     : $(grep '^total:' /tmp/load-10.txt | sed 's/^total: //')"
}

ncpu=$(pidin info | grep -c '^Processor')
nhog=$((ncpu * 4))
echo "load.sh: $ncpu CPUs, ${secs} s per phase"

measure idle

"$load" -t "$nhog" -s $((secs * 3 + 10)) &   # killed below; the timeout is a fallback
hogs=$!
sleep 1
measure load
measure trace
kill $hogs 2>/dev/null
echo "load.sh: trace in /tmp/load.kev ($(ls -l /tmp/load.kev | awk '{print $5}') bytes)"
