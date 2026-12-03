#!/bin/bash
# Load the PLC hard and show that the 10 ms scan does not move, with a kernel
# trace as proof. From this checkout, with the image booted
# (tools/build-image.sh):
#
#   tools/load-test.sh [seconds per phase]      (default 10)
#
# tools/target/load.sh runs three phases on the target: idle; CPU hogs; CPU
# hogs + a kernel trace. From the start of the second phase to the end, the
# build VM also floods the web HMI and the Modbus server (tools/flood.py).
# Results:
#   - the jitter of the measuring scans (FIFO 50 vs priority 10) per phase
#   - the real controller's own scan intervals over the whole test
#   - tools/trace-report.py on the kernel trace
# Everything is also saved to docs/load-test.txt.
#
# The target is a QEMU guest inside a VM (nested virtualization), and the
# floods run on that VM too: some of the worst cases are time the host took
# from the guest, not QNX scheduling. The kernel trace shows which is which.
#
# QNX_BUILD_VM  ssh host of the build VM (default qnx-build)
set -euo pipefail

VM=${QNX_BUILD_VM:-qnx-build}
SECS=${1:-10}
cd "$(dirname "$0")/.."
scp -q tools/trace-report.py tools/flood.py tools/target/load.sh "$VM":/tmp/

ssh -o BatchMode=yes "$VM" bash -s -- "$SECS" <<'EOF' | tee docs/load-test.txt
set -euo pipefail
secs=$1
ip=$(sudo -n virsh net-dhcp-leases default | awk '/ipv4/ {print $1, $2, $5}' | sort | tail -1 | awk '{print $3}' | cut -d/ -f1)
t() { ssh -n -o BatchMode=yes -o StrictHostKeyChecking=accept-new root@"$ip" "$@"; }

echo "QNX-PLC load test, $(date -u '+%Y-%m-%d %H:%M UTC'), target $ip, $secs s per phase"
python3 /tmp/flood.py "$ip" $((2 * secs + 4)) $((secs + 1)) > /tmp/flood.out &
flood=$!

src=/system/share/plc/load.sh
t "[ -e $src ]" || { scp -q /tmp/load.sh root@"$ip":/tmp/load.sh; src=/tmp/load.sh; }
t "sh $src $secs"
wait $flood
cat /tmp/flood.out

echo
# Right after the test the target's sshd can reset a few connections (it ran
# at normal priority under the hogs), so retry; cat, not scp, as the secure
# image has no sftp-server rule.
rm -f /tmp/load.kev
for try in 1 2 3 4 5 6; do
    t "cat /tmp/load.kev" > /tmp/load.kev 2>/dev/null && [ -s /tmp/load.kev ] && break
    sleep 5
done
source ~/qnx800/qnxsdp-env.sh >/dev/null
traceprinter -f /tmp/load.kev > /tmp/load.txt 2>/dev/null
python3 /tmp/trace-report.py /tmp/load.txt
EOF
