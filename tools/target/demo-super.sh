#!/bin/sh
# Runs on the QNX target (from /tmp/plc): plc-super keeps the PLC running
# through a crash, a hang, an I/O manager crash or hang, and gives up on a
# crash loop.
set -u
cd /tmp/plc
PATH=/tmp/plc:$PATH

step()   { echo; echo "=== $*"; }
status() { grep -E "^(state:|DQ )" /dev/plc/io 2>/dev/null || echo "(no /dev/plc/io)"; }
# The plc-super lines logged since the last call.
seen=0
sup()    { awk -v n=$seen 'NR > n' super.log; seen=$(wc -l < super.log); }
events() { grep "^plc-scan: [A-Z]" plc-scan.log | tail -${1:-1}; }
press()  { echo "force di 0 on" > /dev/plc/io; sleep 1; echo "release di 0" > /dev/plc/io; sleep 1; }

slay -f plc-super plc-scan plc-sim plc-iomgr >/dev/null 2>&1
rm -f super.log plc-iomgr.log plc-sim.log plc-scan.log
nohup plc-super -o /tmp/plc 'plc-iomgr' 'plc-sim -r 1000 -R 12 -B 3' 'plc-scan -r 5' \
    </dev/null >super.log 2>&1 &
sleep 3
echo "DQ bits: 0 motor M1 (C1), 1 green lamp, 2 red lamp, 3 infeed release, 4 motor M2 (C2)"

step "1. plc-super starts the I/O manager, then the plant and the PLC; start the line"
sup
press
sleep 2
status
events

step "2. crash: the PLC dies (SIGSEGV). Outputs safe at once, restarted, the line waits for start"
slay -f -s SEGV plc-scan
sleep 1
sup
status
press
sleep 2
events

step "3. hang: the PLC loops forever at priority 50. Watchdog: outputs safe; plc-super kills and restarts it"
slay -f -s USR1 plc-scan
sleep 1
grep "hanging" plc-scan.log | tail -1
sup
status
press
sleep 2
events

step "4. the I/O manager dies: the PLC loses its I/O and dies too; both come back in order"
slay -f -s KILL plc-iomgr
sleep 3
sup
status
press
sleep 2
events

step "5. the I/O manager hangs (SIGSTOP): it does not answer within 200 ms, plc-super kills it"
slay -f -s STOP plc-iomgr
sleep 3
sup
status
press
sleep 2
events

step "6. crash loop: another controller holds the I/O, so every start of the PLC fails. With the crashes above that is 6 deaths in 60 s: plc-super gives up"
pid=$(sed -n 's/.*controller: pid \([0-9]*\).*/\1/p' /dev/plc/io)
kill -KILL "$pid"
nohup plc-scan -l mirror -r 60 </dev/null >rogue.log 2>&1 &
sleep 12
sup
slay -f plc-scan >/dev/null 2>&1

step "7. stop plc-super: it stops the PLC first, then the plant, then the I/O"
slay -f plc-super
sleep 3
sup

exit 0
