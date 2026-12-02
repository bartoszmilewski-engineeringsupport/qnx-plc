#!/bin/sh
# Runs on the QNX target (from /tmp/plc): the conveyor plant with the PLC.
# plc-scan still runs its test program (each output follows the input with
# the same number), which on this I/O map is enough to drive the belt:
#   DQ0 motor          = DI0 start button   -> forced on to start
#   DQ3 infeed release = DI3 motor feedback -> totes enter while it runs
set -u
cd /tmp/plc
PATH=/tmp/plc:$PATH

step() { echo; echo "=== $*"; }
belt() { tail -1 sim.log; }

slay -f plc-scan plc-sim plc-iomgr >/dev/null 2>&1
nohup plc-iomgr </dev/null >iomgr.log 2>&1 &
sleep 1
nohup plc-sim -r 500 </dev/null >sim.log 2>&1 &
nohup plc-scan -r 5 </dev/null >scan.log 2>&1 &
sleep 3

step "1. PLC running, nobody pressed start: belt stopped, totes queue up"
belt

step "2. press start (force DI0 on): belt runs, totes flow"
echo "force di 0 on" > /dev/plc/io
for i in 1 2 3 4 5 6 7 8; do sleep 2; belt; done

step "3. slay the PLC: outputs safe, belt stops"
slay -f plc-scan
sleep 1
belt
grep "^state" /dev/plc/io

step "4. restart the PLC: start is still forced, belt runs again"
nohup plc-scan -r 5 </dev/null >scan.log 2>&1 &
sleep 2
belt

step "5. slay the I/O manager: the simulator drives its outputs to 0"
slay -f plc-iomgr
sleep 1
belt
grep "plc-sim:" sim.log | tail -3
echo "--- plc-scan:"
grep -E "failed|lost" scan.log | tail -1

slay -f plc-scan plc-sim plc-iomgr >/dev/null 2>&1
exit 0
