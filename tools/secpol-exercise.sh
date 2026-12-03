#!/bin/bash
# Run the booted image through everything it does in normal use, so that
# secpolgenerate (image built with QNX_SECPOL=open) records each privilege
# the system needs, then save what it recorded to image/secpol-generated.txt.
#
#   QNX_SECPOL=open tools/build-image.sh     boot an image that records
#   tools/secpol-exercise.sh                 this script
#   (review image/secpol-generated.txt, append it to image/secpol-system.txt)
#   tools/build-image.sh                     build and boot the enforcing image
#
# Never run tools/target/attack.sh on a recording image: the attack's
# privileges would be recorded as needed.
#
# QNX_BUILD_VM  ssh host of the build VM (default qnx-build)
set -euo pipefail

VM=${QNX_BUILD_VM:-qnx-build}
cd "$(dirname "$0")/.."

ssh -o BatchMode=yes "$VM" bash -s > image/secpol-generated.txt <<'EOF'
set -euo pipefail
ip=$(sudo -n virsh net-dhcp-leases default | awk '/ipv4/ {print $1, $2, $5}' | sort | tail -1 | awk '{print $3}' | cut -d/ -f1)
# slay exits with the number of processes it signalled, so no set -e here.
t() { ssh -n -o BatchMode=yes -o StrictHostKeyChecking=accept-new root@"$ip" "$@" || true; }
hmi() { curl -s -m 3 -X POST -H "X-HMI: 1" "http://$ip:8080/api/cmd/$1" >/dev/null; sleep "${2:-1}"; }

echo "exercising $ip" >&2
# The operator: the HMI page and every button.
curl -s -m 3 "http://$ip:8080/" >/dev/null
curl -s -m 3 "http://$ip:8080/api/state" >/dev/null
curl -s -m 3 "http://$ip:8080/api/jitter?since=0" >/dev/null
hmi start 3; hmi jam 2; hmi start 2; hmi motor 2; hmi start 2
hmi estop 1; hmi estop_reset 1; hmi start 2; hmi stop 1

# SCADA: every Modbus function the server has.
python3 ~/qnx-plc/tools/modbus-client.py "$ip" check >&2 || true

# Maintenance from a root shell: look around, read the I/O, logs, a trace.
t 'pidin -f anU_ >/dev/null; cat /dev/plc/io >/dev/null; tail -2 /data/plc/plc-scan.log >/dev/null;
   slog2info >/dev/null 2>&1; true'
t 'on -T plc_modbus_t -u 604:604 true'    # what attack.sh does to take the Modbus identity

# The load test (tools/load-test.sh): measuring scans, CPU hogs, a kernel trace,
# with the HMI and Modbus busy.
( for i in $(seq 200); do curl -s -m 2 "http://$ip:8080/api/state" >/dev/null; done ) &
t 'cd /system/share/plc && sh load.sh 4 >&2'
wait

# Failures plc-super must handle: a crash, a hang, the I/O manager dying.
t 'slay -s KILL plc-scan'; sleep 2
t 'slay -s USR1 plc-scan'; sleep 3     # hang hook: plc-super kills and restarts it
t 'slay -s KILL plc-sim'; sleep 2
t 'slay -s KILL plc-hmi'; sleep 2
t 'slay -s KILL plc-modbus'; sleep 2
t 'slay -s KILL plc-iomgr'; sleep 4
hmi start 2; hmi stop 1
python3 ~/qnx-plc/tools/modbus-client.py "$ip" check >/dev/null 2>&1 || true

t 'cat /dev/secpolgenerate/errors >&2; cat /dev/secpolgenerate/policy'
EOF
echo "saved image/secpol-generated.txt ($(wc -l < image/secpol-generated.txt) lines): review it before use"
