#!/bin/sh
# Runs on the QNX target (from /tmp/plc): the whole PLC under plc-super, with
# the web HMI on port 8080. Logs go to /tmp/plc/<name>.log and super.log.
# Stop with: slay plc-super
set -u
cd /tmp/plc
PATH=/tmp/plc:$PATH

slay -f plc-super plc-modbus plc-hmi plc-scan plc-sim plc-iomgr >/dev/null 2>&1
sleep 1
rm -f super.log plc-iomgr.log plc-sim.log plc-scan.log plc-hmi.log plc-modbus.log
nohup plc-super -o /tmp/plc 'plc-iomgr' 'plc-sim -r 10000' 'plc-scan -r 1' 'plc-hmi -d /tmp/plc -T' 'plc-modbus -W' \
    </dev/null >super.log 2>&1 &
sleep 2
cat super.log
ifconfig | grep "inet " | grep -v 127.0.0.1 | sed 's/^.*inet \([0-9.]*\).*$/HMI: http:\/\/\1:8080\//'
exit 0
