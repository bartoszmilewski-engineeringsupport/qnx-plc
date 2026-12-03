#!/bin/sh
# Play a hacked Modbus server: run plc-attack with exactly the identity
# plc-super gives plc-modbus (security type plc_modbus_t, user 604), and see
# what the system lets it do. Run as root on the target:  sh attack.sh
super=$(pidin -f an | awk '/plc-super/ && !/awk/ { print $1; exit }')
[ -n "$super" ] || { echo "plc-super is not running"; exit 1; }
attack=$(command -v plc-attack || echo ./plc-attack)
if on -T plc_modbus_t true 2>/dev/null; then
    echo "attack.sh: security policy in force; running as type plc_modbus_t, uid 604"
    exec on -T plc_modbus_t -u 604:604 "$attack" super="$super"
fi
echo "attack.sh: no security policy; running as uid 604 only"
exec on -u 604:604 "$attack" super="$super"
