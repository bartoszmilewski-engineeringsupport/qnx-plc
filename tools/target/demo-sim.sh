#!/bin/sh
# Runs on the QNX target (from /tmp/plc): the conveyor PLC program driving the
# simulated plant. Buttons are pressed by forcing inputs in plc-iomgr; faults
# are injected into the plant with signals to plc-sim.
set -u
cd /tmp/plc
PATH=/tmp/plc:$PATH

step()   { echo; echo "=== $*"; }
status() { grep -E "^(state:|field:|DQ )" /dev/plc/io; tail -1 sim.log; }
events() { grep "^plc-scan: [A-Z]" scan.log | tail -${1:-1}; }
press()  { echo "force di 0 on" > /dev/plc/io; sleep 1; echo "release di 0" > /dev/plc/io; sleep 1; }

slay -f plc-scan plc-sim plc-iomgr >/dev/null 2>&1
nohup plc-iomgr </dev/null >iomgr.log 2>&1 &
sleep 1
nohup plc-sim -r 500 -R 12 -B 3 </dev/null >sim.log 2>&1 &
nohup plc-scan -r 5 </dev/null >scan.log 2>&1 &
sleep 3
echo "DQ bits: 0 motor M1 (C1), 1 green lamp, 2 red lamp, 3 infeed release, 4 motor M2 (C2)"

step "1. power up: line stopped, totes queue at the infeed"
status

step "2. press start: belt runs, totes flow, green lamp on"
press
for i in 1 2 3; do sleep 3; tail -1 sim.log; done
status
events

step "3. jam a tote at the outfeed eye: after 8 s of belt running the PLC stops the line, red flashes"
slay -f -s USR1 plc-sim
sleep 14
status
events

step "4. clear the jam, press start to acknowledge, press again to run"
slay -f -s USR1 plc-sim
press
events
press
sleep 8
status
events

step "5. emergency stop: line stops in one scan; release, acknowledge, run"
echo "force di 2 off" > /dev/plc/io
sleep 1
status
events
echo "release di 2" > /dev/plc/io
press
press
sleep 2
events

step "6. slay the PLC: outputs safe. A restarted PLC does not restart the line"
slay -f plc-scan
sleep 1
status
nohup plc-scan -r 5 </dev/null >scan.log 2>&1 &
sleep 2
status
press
sleep 2
events

step "7. broken motor: no running feedback within 1 s is a fault (the belt may first be paused for a busy downstream)"
slay -f -s USR2 plc-sim
sleep 6
events
slay -f -s USR2 plc-sim

step "8. broken M2 (the takeaway C2): C1 stops at once, then no M2 feedback within 1 s is a fault"
press
press
sleep 3
slay -f -s 41 plc-sim
sleep 3
status
events
slay -f -s 41 plc-sim

step "plc-scan jitter while all this ran"
grep "scans=" scan.log | tail -2

slay -f plc-scan plc-sim plc-iomgr >/dev/null 2>&1
exit 0
