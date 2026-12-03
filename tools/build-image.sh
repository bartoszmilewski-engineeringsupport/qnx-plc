#!/bin/bash
# Build a QNX 8.0 QEMU image that starts QNX-PLC at boot, power it on, and
# measure the time from power-on to the PLC controlling the outputs.
#
#   tools/build-image.sh          build the programs and the image, then boot it
#   tools/build-image.sh boot     power-cycle the existing image and time it
#
# Runs from this checkout: builds the programs on the build VM (tools/vm-build.sh
# build), adds image/*.custom to the mkqnximage snippets in ~/qnxvm/local/
# (the originals are kept in local/snippets.orig), rebuilds the image, boots it
# headless and waits until the HMI reports the outputs live.
#
# Security policy (QNX_SECPOL, mkqnximage --secpol):
#   secure  the policy image/secpol-plc.txt + image/secpol-system.txt is
#           enforced (the default once secpol-system.txt exists)
#   open    nothing is enforced; secpolgenerate records every privilege the
#           system uses, beyond the policy above, in /dev/secpolgenerate/policy
#           on the target: run the system through its paces, then append
#           that to image/secpol-system.txt (how: README, "Security policy")
#   no      no security policy (the default before secpol-system.txt exists)
#
# QNX_BUILD_VM  ssh host of the build VM (default qnx-build)
set -euo pipefail

VM=${QNX_BUILD_VM:-qnx-build}
SSH=(ssh -o BatchMode=yes -o ConnectTimeout=10)

MODE=${1:-build}
case "$MODE" in
    build|boot) ;;
    *) echo "usage: tools/build-image.sh [build|boot]" >&2; exit 1 ;;
esac
cd "$(dirname "$0")/.."
if [ -e image/secpol-system.txt ]; then SECPOL=${QNX_SECPOL:-secure}; else SECPOL=${QNX_SECPOL:-no}; fi
case "$SECPOL" in
    no|open) ;;
    secure) [ -e image/secpol-system.txt ] || { echo "secure needs image/secpol-system.txt: build with QNX_SECPOL=open first"; exit 1; } ;;
    *) echo "QNX_SECPOL must be no, open or secure"; exit 1 ;;
esac
[ "$MODE" = boot ] || tools/vm-build.sh build

cat tools/target-lease.sh - <<'EOF' | "${SSH[@]}" "$VM" bash -s -- "$MODE" "$SECPOL"
set -euo pipefail
# bash reads this script from stdin: a command that could read stdin gets
# </dev/null, or it would eat the rest of the script.
source ~/qnx800/qnxsdp-env.sh >/dev/null
cd ~/qnxvm

[ -d local/snippets.orig ] || cp -r local/snippets local/snippets.orig
for f in system_files.custom post_start.custom; do
    sed "s|@PLC@|$HOME/qnx-plc|g" ~/qnx-plc/image/$f > local/snippets/$f
done

mkqnximage --stop </dev/null >/dev/null 2>&1 || true
if [ "$1" != boot ]; then
    policy=none
    if [ "$2" != no ]; then
        policy=$HOME/qnxvm/local/qnx-plc-policy.txt
        cat ~/qnx-plc/image/secpol-plc.txt > "$policy"
        [ ! -e ~/qnx-plc/image/secpol-system.txt ] || cat ~/qnx-plc/image/secpol-system.txt >> "$policy"
    fi
    echo "building the image (security policy: $2) ..."
    mkqnximage --build --secpol="$2" --policy="$policy" </dev/null >/tmp/mkqnximage-build.log 2>&1 ||
        { tail -20 /tmp/mkqnximage-build.log; exit 1; }
fi

# The image's lease, by its MAC address (tools/target-lease.sh). Fail now if
# the image has no MAC address, not after the 120 s wait below.
target_lease >/dev/null

echo "powering on ..."
t0=$(date +%s.%N)
setsid mkqnximage --run=-h </dev/null >/tmp/mkqnximage-run.log 2>&1 &

# Wait until the HMI answers and plc-iomgr reports the outputs live (state RUN).
deadline=$(( $(date +%s) + 120 ))
ip=
state=
until ip=$(target_lease || true); [ -n "$ip" ] && state=$(curl -s -m 1 "http://$ip:8080/api/state" 2>/dev/null) &&
      grep -q '"io":{"ok":true,"state":"RUN"' <<<"$state"; do
    [ "$(date +%s)" -lt "$deadline" ] || { echo "the PLC did not come up within 120 s"; exit 1; }
    sleep 0.1
done
t1=$(date +%s.%N)

# uptime_s is the target's CLOCK_MONOTONIC (time since the QNX kernel started):
# it dates the kernel start on the host clock and so splits the total.
up=$(grep -o '"uptime_s":[0-9.]*' <<<"$state" | cut -d: -f2)
first=$(grep -o '"first_scan_s":[0-9.]*' <<<"$state" | cut -d: -f2)
awk -v a="$t0" -v b="$t1" -v up="$up" -v first="$first" 'BEGIN {
    k = (b - up) - a
    printf "power-on to PLC in control (first scan, outputs live): %.1f s\n", k + first
    printf "  QEMU start, BIOS, kernel load : %4.1f s\n", k
    printf "  QNX startup to first PLC scan : %4.1f s\n", first
    printf "power-on to HMI reachable from this host: %.1f s (the rest is DHCP)\n", b - a
}'

target_pin_keys "$ip"
ssh -n "${TARGET_SSH_OPTS[@]}" root@"$ip" 'cat /data/plc/super.log'
echo "HMI: http://$ip:8080/   Modbus TCP: $ip:502"
EOF
