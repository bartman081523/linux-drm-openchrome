#!/bin/bash
# netconsole-early-config.sh - bind netconsole without waiting for routing.
#
# WHY A SECOND SCRIPT
# ===================
# setup-netconsole.sh derives the interface like this:
#
#     IF=$(ip route get "$REMOTE_IP" | grep -o 'dev [a-z0-9]*' | cut -d' ' -f2)
#
# At sysinit there is no route yet (NetworkManager has not run), so IF is empty,
# the script fails, and netconsole only ever came up once routing existed - at
# ~22 s. That single line was the whole delay.
#
# This script writes the configfs fields directly with a known interface name.
# No route, no NetworkManager, no udev lookup.
#
# MEASURED CONSTRAINTS
# ====================
#   via-rhine registers the netdev as eth0 at ~2.07 s
#   udev renames it to enp0s18 at ~13.3 s
#   the PHY reports carrier only when the switch port is trained
# netpoll needs the device to exist and be administratively UP. Both names are
# tried; whichever exists with carrier wins. A netdev bound under one name keeps
# working after the rename, because renaming does not unregister it.

set -u

TIMEOUT=${NETCONSOLE_WAIT_TIMEOUT:-240}
CANDIDATES=${NETCONSOLE_IFACES:-"eth0 enp0s18"}
LOCAL_IP=${NETCONSOLE_LOCAL_IP:-192.168.178.85}
REMOTE_IP=${NETCONSOLE_REMOTE_IP:-192.168.178.21}
REMOTE_PORT=${NETCONSOLE_REMOTE_PORT:-6666}
LOCAL_PORT=${NETCONSOLE_LOCAL_PORT:-6665}
REMOTE_MAC=${NETCONSOLE_REMOTE_MAC:-74:56:3c:ed:62:21}
T=/sys/kernel/config/netconsole/target1

log() { echo "netconsole-early: $*" > /dev/kmsg 2>/dev/null || echo "netconsole-early: $*"; }

enabled() { [ "$(cat "$T/enabled" 2>/dev/null)" = "1" ]; }

if enabled; then
    log "already enabled on $(cat "$T/dev_name" 2>/dev/null), nothing to do"
    exit 0
fi

modprobe netconsole 2>/dev/null || true
[ -d /sys/kernel/config/netconsole ] || mount -t configfs none /sys/kernel/config 2>/dev/null || true

waited=0
while [ "$waited" -lt "$TIMEOUT" ]; do
    for IFACE in $CANDIDATES; do
        [ -e "/sys/class/net/$IFACE" ] || continue
        carrier=$(cat "/sys/class/net/$IFACE/carrier" 2>/dev/null || echo 0)
        [ "$carrier" = "1" ] || continue

        # A fresh target is the only reliable way: a half-written one cannot be
        # repaired, and stale fields would silently produce the wrong channel.
        if [ -d "$T" ]; then
            echo 0 > "$T/enabled" 2>/dev/null || true
            rmdir "$T" 2>/dev/null || true
        fi
        mkdir -p "$T" 2>/dev/null || { log "cannot create target"; break; }

        printf '%s' "$IFACE"        > "$T/dev_name"    2>/dev/null || true
        printf '%s' "$LOCAL_IP"     > "$T/local_ip"    2>/dev/null || true
        printf '%s' "$REMOTE_IP"    > "$T/remote_ip"   2>/dev/null || true
        printf '%s' "$REMOTE_MAC"   > "$T/remote_mac"  2>/dev/null || true
        printf '%s' "$REMOTE_PORT"  > "$T/remote_port" 2>/dev/null || true
        printf '%s' "$LOCAL_PORT"   > "$T/local_port"  2>/dev/null || true

        # Verify the fields before enabling, then enable and verify the result.
        bad=0
        [ "$(cat "$T/dev_name"    2>/dev/null)" = "$IFACE"      ] || bad=1
        [ "$(cat "$T/local_ip"    2>/dev/null)" = "$LOCAL_IP"   ] || bad=1
        [ "$(cat "$T/remote_ip"   2>/dev/null)" = "$REMOTE_IP"  ] || bad=1
        [ "$(cat "$T/remote_port" 2>/dev/null)" = "$REMOTE_PORT" ] || bad=1
        [ "$(cat "$T/local_port"  2>/dev/null)" = "$LOCAL_PORT" ] || bad=1
        if [ "$bad" -ne 0 ]; then
            log "field mismatch on $IFACE, retrying"
            continue
        fi

        printf '1' > "$T/enabled" 2>/dev/null || true
        if enabled; then
            log "enabled at ${waited}s on $IFACE -> $REMOTE_IP:$REMOTE_PORT"
            exit 0
        fi
        log "enable refused on $IFACE at ${waited}s"
    done
    sleep 1
    waited=$((waited + 1))
done

log "gave up after ${TIMEOUT}s"
exit 1
