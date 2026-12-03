# Shared by the scripts that reach the QNX target from the build VM
# (tools/vm-build.sh, build-image.sh, load-test.sh, secpol-exercise.sh).
# It runs on the build VM, not here: each script sends this file ahead of its
# own script, as in
#
#   cat tools/target-lease.sh - <<'EOF' | ssh "$VM" bash -s -- ...
#
# so it only defines things and has no #! line.
#
# Finding the target: other guests (the codelab VM, for one) take leases on
# the same libvirt network, so the target is the newest lease for the MAC
# address of the image in ~/qnxvm (OPT_MACADDR in local/options), never just
# the newest lease. A rebuilt image gets a new DHCP client id and so a new
# lease while the old one is still listed: hence the newest.
#
# Host keys: the guest's address comes from DHCP, and an address can later go
# to another guest or a rebuilt image, so a key recorded for it by
# StrictHostKeyChecking=accept-new goes stale and ssh refuses with "REMOTE
# HOST IDENTIFICATION HAS CHANGED". mkqnximage keeps the image's host keys in
# ~/qnxvm/local/misc_files, so before each run target_pin_keys writes the
# public ones for the address found into a known_hosts file of our own: ssh
# checks the real key, never a stale one, and ~/.ssh/known_hosts is left
# alone. An address given with QNX_TARGET is trusted on first use instead,
# in the same file.

TARGET_KNOWN_HOSTS=$HOME/.ssh/known_hosts.qnx-plc
TARGET_SSH_OPTS=(-o BatchMode=yes -o ConnectTimeout=10 -o StrictHostKeyChecking=accept-new
                 -o "UserKnownHostsFile=$TARGET_KNOWN_HOSTS")

# target_lease: the IPv4 address of the image's newest lease; prints nothing
# if it has none. Fails if the image has no MAC address yet.
target_lease() {
    local mac
    mac=$(sed -n "s/^OPT_MACADDR='\(.*\)'/\1/p" "$HOME/qnxvm/local/options" 2>/dev/null || true)
    case "$mac" in
        [0-9a-fA-F][0-9a-fA-F]:??:??:??:??:??) ;;
        *) echo "no MAC address (OPT_MACADDR) in ~/qnxvm/local/options: build the image first" >&2
           return 1 ;;
    esac
    sudo -n virsh net-dhcp-leases default </dev/null |
        awk -v m="$mac" 'tolower($3) == tolower(m) && $4 == "ipv4" {print $1, $2, $5}' |
        sort | tail -1 | awk '{print $3}' | cut -d/ -f1
}

# target_pin_keys IP: record the image's own host keys for IP.
target_pin_keys() {
    local ip=$1 k
    mkdir -p "$HOME/.ssh"
    touch "$TARGET_KNOWN_HOSTS"
    ssh-keygen -R "$ip" -f "$TARGET_KNOWN_HOSTS" >/dev/null 2>&1 || true
    for k in "$HOME"/qnxvm/local/misc_files/ssh_host_*_key.pub; do
        if [ -e "$k" ]; then
            printf '%s %s\n' "$ip" "$(cut -d' ' -f1,2 "$k")" >> "$TARGET_KNOWN_HOSTS"
        fi
    done
}

# target_ip [IP|auto]: IP if one is given (QNX_TARGET), else the image's
# lease with its keys pinned. Prints the address; fails if there is none.
target_ip() {
    local ip=${1:-auto}
    if [ "$ip" != auto ]; then
        echo "$ip"
        return 0
    fi
    ip=$(target_lease) || return 1
    if [ -z "$ip" ]; then
        echo "the image in ~/qnxvm has no DHCP lease: is it running? (tools/build-image.sh boot)" >&2
        return 1
    fi
    target_pin_keys "$ip"
    echo "$ip"
}
