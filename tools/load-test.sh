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
# Everything is also saved to docs/load-test.txt, once the run has succeeded.
#
# The target is a QEMU guest inside a VM (nested virtualization), and the
# floods run on that VM too: some of the worst cases are time the host took
# from the guest, not QNX scheduling. The kernel trace shows which is which.
#
# QNX_BUILD_VM  ssh host of the build VM (default qnx-build)
# QNX_TARGET    IP of the QNX target (default: the image's DHCP lease,
#               tools/target-lease.sh)
set -euo pipefail

VM=${QNX_BUILD_VM:-qnx-build}
SECS=${1:-10}
if ! [[ $SECS =~ ^[1-9][0-9]*$ ]]; then
    echo "usage: tools/load-test.sh [seconds per phase, a whole number from 1]" >&2
    exit 1
fi
cd "$(dirname "$0")/.."
scp -q tools/trace-report.py tools/flood.py tools/target/load.sh "$VM":/tmp/

# Write to a temporary file and keep it only if the whole run succeeded, so a
# failed run does not wipe the last good docs/load-test.txt.
out=docs/load-test.txt
tmp=$out.new
trap 'rm -f "$tmp"' EXIT
cat tools/target-lease.sh - <<'EOF' | ssh -o BatchMode=yes "$VM" bash -s -- "$SECS" "${QNX_TARGET:-auto}" | tee "$tmp"
set -euo pipefail
secs=$1
ip=$(target_ip "$2")
t() { ssh -n "${TARGET_SSH_OPTS[@]}" root@"$ip" "$@"; }

echo "QNX-PLC load test, $(date -u '+%Y-%m-%d %H:%M UTC'), target $ip, $secs s per phase"
python3 /tmp/flood.py "$ip" $((2 * secs + 4)) $((secs + 1)) > /tmp/flood.out &
flood=$!

src=/system/share/plc/load.sh
t "[ -e $src ]" || { scp -q "${TARGET_SSH_OPTS[@]}" /tmp/load.sh root@"$ip":/tmp/load.sh; src=/tmp/load.sh; }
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
mv "$tmp" "$out"
