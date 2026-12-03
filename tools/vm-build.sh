#!/bin/bash
# Copy this working tree to the Linux build VM, run the host tests and the QNX
# build there, copy the programs to /tmp/plc on the QNX target in QEMU, and
# optionally run a shell command on the target with /tmp/plc on its PATH.
#
#   tools/vm-build.sh                                  test + build + deploy
#   tools/vm-build.sh build                            test + build only
#   tools/vm-build.sh sh 'plc-scan -i none -n 500'     ... then run on QNX
#
# Deploying stops any running plc-* programs on the target first.
#
# QNX_BUILD_VM  ssh host of the build VM (default qnx-build)
# QNX_TARGET    IP of the QNX target (default: newest libvirt DHCP lease)
set -euo pipefail

VM=${QNX_BUILD_VM:-qnx-build}
DIR=qnx-plc
SSH=(ssh -o BatchMode=yes -o ConnectTimeout=10)

cd "$(dirname "$0")/.."

# --ignore-failed-read: a tracked file deleted but not yet committed is skipped
git ls-files -z --cached --others --exclude-standard \
    | tar --null --ignore-failed-read -T - -czf - \
    | "${SSH[@]}" "$VM" "rm -rf ~/$DIR && mkdir -p ~/$DIR && tar xzf - -C ~/$DIR"

"${SSH[@]}" "$VM" "source ~/qnx800/qnxsdp-env.sh >/dev/null && make -s -C ~/$DIR test all"
[ "${1:-}" = build ] && exit 0

CMD=
if [ "${1:-}" = sh ]; then
    CMD=${2:?command to run on the target}
fi

# ssh joins its arguments into one remote command line, so quote each value
# and never send an empty one (it would vanish and shift the rest).
REMOTE="bash -s -- $(printf '%q ' "${QNX_TARGET:-auto}" "${CMD:-none}")"
"${SSH[@]}" "$VM" "$REMOTE" <<'EOF'
set -euo pipefail
target=$1; cmd=$2
if [ "$target" = auto ]; then
    target=$(sudo -n virsh net-dhcp-leases default | awk '/ipv4/ {print $1, $2, $5}' | sort | tail -1 | awk '{print $3}' | cut -d/ -f1 || true)
fi
if [ -z "$target" ]; then
    echo "no QNX target running (cd ~/qnxvm && mkqnximage --run=-h); built but not deployed"
    exit 1
fi
opts=(-o BatchMode=yes -o StrictHostKeyChecking=accept-new -o ConnectTimeout=10)
ssh -n "${opts[@]}" root@"$target" \
    'for p in plc-super plc-modbus plc-hmi plc-scan plc-sim plc-iomgr; do slay -f "$p" >/dev/null 2>&1 || true; done
     running() { pidin -f n | grep -q "/plc-"; }
     i=0; while running && [ $i -lt 20 ]; do sleep 0.2; i=$((i+1)); done
     for p in plc-super plc-modbus plc-hmi plc-scan plc-sim plc-iomgr; do slay -f -s KILL "$p" >/dev/null 2>&1 || true; done
     i=0; while running && [ $i -lt 10 ]; do sleep 0.2; i=$((i+1)); done
     # QNX keeps an executable busy for a moment after its process is gone:
     # wait until every binary can be written, or scp fails with "Resource busy".
     i=0; while [ $i -lt 50 ]; do
         busy=0
         for f in /tmp/plc/plc-*; do
             case "$f" in *.log) ;; *) [ -f "$f" ] && { ( : >> "$f" ) 2>/dev/null || busy=1; } ;; esac
         done
         [ $busy = 0 ] && break
         sleep 0.2; i=$((i+1))
     done
     mkdir -p /tmp/plc'
scp -q -r "${opts[@]}" ~/qnx-plc/build/gcc_ntox86_64/plc-* ~/qnx-plc/tools/target/* root@"$target":/tmp/plc/
ssh -n "${opts[@]}" root@"$target" 'chmod +x /tmp/plc/plc-* /tmp/plc/*.sh'
echo "deployed to $target:/tmp/plc"
[ "$cmd" = none ] && exit 0
ssh -n "${opts[@]}" root@"$target" "PATH=/tmp/plc:\$PATH; cd /tmp/plc; $cmd"
EOF
