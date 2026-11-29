#!/bin/sh
# setup-netconsole.sh — kernel console over UDP, configured the way it actually works.
#
# WHY NETCONSOLE HERE
# ===================
# The failure mode this project keeps hitting is a wedged PCI bus on the
# VIA Chrome9. When the bus hangs, interrupts stop being serviced, so the
# scheduler stops, so userspace watchdog daemons stop. A serial console needs a
# working UART interrupt path; netconsole's netpoll sends from inside printk,
# straight through the NIC, without interrupts or workqueues. That is the one
# channel that may still speak when the machine otherwise looks dead.
#
# THE TWO MISTAKES THAT COST THE MOST TIME
# ========================================
# 1. `local_mac` is READ-ONLY once `dev_name` is set. The kernel derives it from
#    the device and rejects writes with EACCES:
#
#        /sys/kernel/config/netconsole/target1/local_mac: Permission denied
#
#    That looks like a permissions problem. It is not — it is the kernel saying
#    "I already know this, and you do not get to disagree." Write `dev_name`
#    and leave `local_mac` alone; it fills itself with the real device address.
#
# 2. netconsole is a CONSOLE, not a log. It receives only what the kernel would
#    print to a console, which is filtered by `console_loglevel`. With the
#    default value of 4, a level-4 message never reaches netconsole even though
#    `dmesg` shows it, and even though the interface TX counter rises. Raise it
#    to 7 so warnings and above go out. Oops/panic are level 0-2 and pass at any
#    sane setting, so this is belt-and-braces, not the critical part.
#
# 3. `remote_mac` must be supplied. The configfs interface does NOT ARP-resolve
#    it: if it is left alone it stays ff:ff:ff:ff:ff:ff, `enabled` reads 1, the
#    NIC TX counter still rises, and every datagram is addressed to broadcast and
#    thrown away by the collector's stack. Measured: 4 enable/disable cycles all
#    left it at ff:ff:ff:ff:ff:ff. So resolve it ourselves below via ARP.
#
# ORDER: dev_name first (it pins local_mac), then the remote side including its
# MAC, then ports, then `enabled` last. Every field is read back before enabling,
# so a silent failure is caught instead of believed.
#
# Usage:
#   sudo ./setup-netconsole.sh <remote_ip> <remote_port> [local_port]
#   sudo ./setup-netconsole.sh --status
#   sudo ./setup-netconsole.sh --off

set -eu

TARGET_DIR=/sys/kernel/config/netconsole/target1

show_status() {
    [ -d "$TARGET_DIR" ] || { echo "no target configured"; return 1; }
    for f in dev_name local_ip local_mac local_port remote_ip remote_mac remote_port enabled; do
        [ -e "$TARGET_DIR/$f" ] || continue
        printf '  %-12s = %s\n' "$f" "$(cat "$TARGET_DIR/$f" 2>/dev/null || echo '<unreadable>')"
    done
    printf '  %-12s = %s\n' "printk" "$(cat /proc/sys/kernel/printk)"
    printf '  %-12s = %s\n' "netcon-console" "$(grep -c '^netcon' /proc/consoles 2>/dev/null || echo 0)"
}

case "${1:-}" in
--status)
    show_status
    exit 0
    ;;
--off)
    if [ -d "$TARGET_DIR" ]; then
        echo 0 > "$TARGET_DIR/enabled" 2>/dev/null || true
        rmdir "$TARGET_DIR" 2>/dev/null || true
        echo "target removed"
    else
        echo "no target present"
    fi
    exit 0
    ;;
esac

REMOTE_IP="${1:?usage: $0 <remote_ip> <remote_port> [local_port]}"
REMOTE_PORT="${2:?usage: $0 <remote_ip> <remote_port> [local_port]}"
LOCAL_PORT="${3:-6666}"

if [ "$(id -u)" -ne 0 ]; then
    echo "must run as root" >&2
    exit 1
fi

# --- discover the interface that can actually reach the collector ------------
IF=$(ip route get "$REMOTE_IP" 2>/dev/null | grep -o 'dev [a-z0-9]*' | cut -d' ' -f2)
if [ -z "$IF" ]; then
    echo "ERROR: no route to $REMOTE_IP" >&2
    exit 2
fi
MAC=$(cat "/sys/class/net/$IF/address")
LOCAL_IP=$(ip -4 addr show "$IF" | grep -o 'inet [0-9.]*' | head -1 | cut -d' ' -f2)

# --- resolve the collector MAC ----------------------------------------------
# configfs does NOT ARP-resolve remote_mac. Left unset it stays
# ff:ff:ff:ff:ff:ff, `enabled` reads 1, the NIC TX counter rises, and every
# datagram is addressed to broadcast and dropped by the collector's stack. That
# silent failure is the reason the first working setup needed a hand-written
# MAC. So: take it from the neighbour table, and force an ARP entry if absent.
REMOTE_MAC="${REMOTE_MAC_OVERRIDE:-}"
# Parse by pattern, not by column. `ip neigh show <ip> dev <if>` omits the "dev"
# column that the unfiltered listing prints, so the MAC moves between field 3
# and field 5 depending on the arguments. Matching "lladdr <mac>" is stable.
if [ -z "$REMOTE_MAC" ]; then
    REMOTE_MAC=$(ip neigh show "$REMOTE_IP" dev "$IF" 2>/dev/null \
                 | grep -o 'lladdr [0-9a-f:]*' | head -1 | cut -d' ' -f2 || true)
fi
if [ -z "$REMOTE_MAC" ]; then
    ping -c1 -W1 "$REMOTE_IP" >/dev/null 2>&1 || true
    REMOTE_MAC=$(ip neigh show "$REMOTE_IP" dev "$IF" 2>/dev/null \
                 | grep -o 'lladdr [0-9a-f:]*' | head -1 | cut -d' ' -f2 || true)
fi
if [ -z "$REMOTE_MAC" ]; then
    echo "ERROR: cannot resolve MAC of $REMOTE_IP on $IF (no ARP entry)" >&2
    echo "Fix: ping $REMOTE_IP once, or pass REMOTE_MAC_OVERRIDE=aa:bb:cc:dd:ee:ff" >&2
    exit 6
fi

echo "interface : $IF ($MAC, $LOCAL_IP)"
echo "collector : $REMOTE_IP:$REMOTE_PORT ($REMOTE_MAC)"
echo

modprobe netconsole 2>/dev/null || true

if [ ! -d /sys/kernel/config/netconsole ]; then
    mount -t configfs none /sys/kernel/config 2>/dev/null || true
fi
if [ ! -d /sys/kernel/config/netconsole ]; then
    echo "ERROR: configfs netconsole missing; try the module-parameter route" >&2
    exit 3
fi

# --- rebuild the target from scratch ----------------------------------------
# A partially written target cannot be repaired; tear it down and start clean.
if [ -d "$TARGET_DIR" ]; then
    echo 0 > "$TARGET_DIR/enabled" 2>/dev/null || true
    rmdir "$TARGET_DIR" 2>/dev/null || true
fi
mkdir -p "$TARGET_DIR"

# --- write in the order the kernel enforces --------------------------------
printf '%s' "$IF"           > "$TARGET_DIR/dev_name"
printf '%s' "$LOCAL_IP"     > "$TARGET_DIR/local_ip"
# local_mac intentionally NOT written: read-only once dev_name is set.
printf '%s' "$REMOTE_IP"    > "$TARGET_DIR/remote_ip"
printf '%s' "$REMOTE_MAC"   > "$TARGET_DIR/remote_mac"
printf '%s' "$REMOTE_PORT"  > "$TARGET_DIR/remote_port"
printf '%s' "$LOCAL_PORT"   > "$TARGET_DIR/local_port"

# --- verify against what we asked for, not against "no error" ---------------
echo "--- readback before enabling ---"
fail=0
check() {
    got=$(cat "$TARGET_DIR/$1" 2>/dev/null || echo '<unreadable>')
    printf '  %-12s = %-18s (want %s)\n' "$1" "$got" "$2"
    [ "$got" = "$2" ] || { echo "    MISMATCH" >&2; fail=1; }
}
check dev_name    "$IF"
check local_ip    "$LOCAL_IP"
check remote_ip   "$REMOTE_IP"
check remote_mac  "$REMOTE_MAC"
check remote_port "$REMOTE_PORT"
check local_port  "$LOCAL_PORT"
# local_mac is deliberately NOT checked here: it stays ff:ff:ff:ff:ff:ff until
# `enabled` is written, when the kernel resolves it from the device. Checked after.
[ "$fail" -ne 0 ] && { echo "ERROR: refusing to enable a misconfigured target" >&2; exit 4; }

# --- make sure the console actually forwards ---------------------------------
# console_loglevel gate: a level-4 line is invisible on a console set to 4.
echo 7 > /proc/sys/kernel/printk

# --- enable last -------------------------------------------------------------
printf '1' > "$TARGET_DIR/enabled"
echo
echo "--- enabled ---"
show_status

# --- after enable both MACs must be real ------------------------------------
# local_mac is resolved by the kernel at enable time; remote_mac is the one we
# wrote. If either is still broadcast, netpoll is sending into the void while
# `enabled` claims success - refuse to call that a working channel.
fail2=0
for f in local_mac remote_mac; do
    v=$(cat "$TARGET_DIR/$f" 2>/dev/null || echo '<unreadable>')
    case "$v" in
    ff:ff:ff:ff:ff:ff | 00:00:00:00:00:00 | '<unreadable>')
        echo "ERROR: $f is '$v' after enable" >&2
        fail2=1
        ;;
    esac
done
[ "$fail2" -ne 0 ] && { echo "ERROR: target enabled but cannot address packets" >&2; exit 5; }

# --- prove it by emitting one line ------------------------------------------
MARK="netconsole-selftest-$(date +%s)"
printf '<3>%s\n' "$MARK" > /dev/kmsg
echo
echo "marker sent: $MARK"
echo "If the collector shows '$MARK', the channel is live."
echo "If not: collector must bind 0.0.0.0:$LOCAL_PORT and no firewall may drop"
echo "inbound UDP on that port."
