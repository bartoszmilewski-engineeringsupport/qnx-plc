#!/bin/sh
# Runs on the QNX target (from /tmp/plc): exercises plc-iomgr and plc-scan.
#   1. outputs are safe until a controller claims the I/O
#   2. forced inputs reach the controller, its outputs reach the field
#   3. a second controller is refused
#   4. killing the controller (slay) drops the outputs to safe at once
#   5. freezing the controller (SIGSTOP) trips the watchdog
set -u
cd /tmp/plc
PATH=/tmp/plc:$PATH

step() { echo; echo "=== $*"; }
show() { cat /dev/plc/io | grep -E "^(state|safe|DI|DQ)"; }

slay -f plc-scan plc-iomgr >/dev/null 2>&1
nohup plc-iomgr </dev/null >iomgr.log 2>&1 &
sleep 1

step "1. plc-iomgr running, no controller"
ls -l /dev/plc
show

step "2. force DI0 and DI5 on, start plc-scan with the mirror test program (DQn = DIn)"
echo "force di 0 on" > /dev/plc/io
echo "force di 5 on" > /dev/plc/io
nohup plc-scan -l mirror -r 1 </dev/null >scan.log 2>&1 &
sleep 2
show
echo "--- plc-scan: jitter and I/O message round trip over the last second:"
grep "scans=" scan.log | tail -1

step "3. a second controller is refused"
plc-scan -l mirror -n 10 2>&1

step "4. slay plc-scan: outputs must drop to safe"
slay -f plc-scan
sleep 1
show

step "5. restart plc-scan, then freeze it with SIGSTOP"
nohup plc-scan -l mirror -r 1 </dev/null >scan.log 2>&1 &
sleep 2
show
slay -f -s STOP plc-scan
sleep 1
show
slay -f -s CONT plc-scan
sleep 1
echo "--- plc-scan after SIGCONT:"
grep -v "^ " scan.log | tail -3

step "bad command is rejected"
echo "force di 40 on" > /dev/plc/io && echo "accepted?!" || echo "rejected (ok)"
echo "release all" > /dev/plc/io

step "plc-iomgr log"
cat iomgr.log
slay -f plc-scan plc-iomgr >/dev/null 2>&1
exit 0
