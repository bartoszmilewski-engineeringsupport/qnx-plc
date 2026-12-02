#!/bin/bash
# Copy this working tree to the Linux build VM, run the host tests and the QNX
# build there, and optionally run a program on the QNX target in QEMU.
#
#   tools/vm-build.sh                      test + build
#   tools/vm-build.sh run plc-scan -n 500  test + build + run on QNX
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

"${SSH[@]}" "$VM" "source ~/qnx800/qnxsdp-env.sh >/dev/null && make -C ~/$DIR test all"

[ "${1:-}" = run ] || exit 0
shift
PROG=${1:?program to run}
shift

# ssh joins its arguments into one remote command line, so quote each value
# and never send an empty one (it would vanish and shift the rest).
ARGS=
[ $# -gt 0 ] && ARGS=$(printf '%q ' "$@")
REMOTE="bash -s -- $(printf '%q ' "$PROG" "${QNX_TARGET:-auto}" "$ARGS")"
"${SSH[@]}" "$VM" "$REMOTE" <<'EOF'
set -euo pipefail
prog=$1; target=$2; args=$3
if [ "$target" = auto ]; then
    target=$(sudo -n virsh net-dhcp-leases default | awk '/ipv4/ {print $5}' | cut -d/ -f1 | tail -1 || true)
fi
[ -n "$target" ] || { echo "no QNX target running (cd ~/qnxvm && mkqnximage --run=-h)"; exit 1; }
opts=(-o BatchMode=yes -o StrictHostKeyChecking=accept-new -o ConnectTimeout=10)
scp -q "${opts[@]}" ~/qnx-plc/build/gcc_ntox86_64/"$prog" root@"$target":/tmp/"$prog"
ssh "${opts[@]}" root@"$target" "/tmp/$prog $args"
EOF
