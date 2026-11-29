#!/bin/bash
# netconsole-waiter.sh - configure netconsole as early as the hardware allows.
#
# MEASURED FACTS THAT SHAPED THIS SCRIPT
# ======================================
# 1. The old unit was ordered After=network-online.target. First packet reached
#    the collector at ~22 s. Useless exactly when a boot hangs before that.
#
# 2. The `netconsole=` kernel parameter is accepted at 2.08 s
#    ("network logging started") but delivered ZERO packets, because the switch
#    port has no link that early (via-rhine carrier comes up ~13 s). It stays on
#    the cmdline as a best-effort channel, not the reliable one.
#
# 3. via-rhine registers the netdev as **eth0** at ~2.07 s and udev renames it to
#    enp0s18 at ~13.3 s. Polling only for enp0s18 therefore wasted 11 s - that
#    was the whole reason the first version still started at 22 s.
#
# So: poll for BOTH names, take whichever appears, and let netpoll keep running
# across the rename (renaming does not unregister the netdev, so an interface
# bound as eth0 continues to work after it becomes enp0s18).
#
# It must not block boot: Type=simple, and it exits on its own.

set -u

TIMEOUT=${NETCONSOLE_WAIT_TIMEOUT:-240}
# Order matters: the early name first, so we bind as soon as the driver probes.
CANDIDATES=${NETCONSOLE_IFACES:-"eth0 enp0s18"}
LOCAL_IP=${NETCONSOLE_LOCAL_IP:-192.168.178.85}
REMOTE_IP=${NETCONSOLE_REMOTE_IP:-192.168.178.21}
REMOTE_PORT=${NETCONSOLE_REMOTE_PORT:-6666}
LOCAL_PORT=${NETCONSOLE_LOCAL_PORT:-6665}
REMOTE_MAC=${NETCONSOLE_REMOTE_MAC:-74:56:3c:ed:62:21}
SETUP=/usr/local/sbin/setup-netconsole.sh

log() { echo "netconsole-waiter: $*" > /dev/kmsg 2>/dev/null || echo "netconsole-waiter: $*"; }

# Do not disturb a channel that already works.
if [ "$(cat /sys/kernel/config/netconsole/target1/enabled 2>/dev/null)" = "1" ]; then
    log "channel already enabled, nothing to do"
    exit 0
fi

# setup-netconsole.sh discovers IF/LOCAL_IP/MAC itself; override its IF choice by
# exporting the name we picked, if the script honours it.
waited=0
tried=""
while [ "$waited" -lt "$TIMEOUT" ]; do
    for IFACE in $CANDIDATES; do
        [ -e "/sys/class/net/$IFACE" ] || continue
        carrier=$(cat "/sys/class/net/$IFACE/carrier" 2>/dev/null || echo 0)
        [ "$carrier" = "1" ] || continue

        log "$IFACE has carrier at ${waited}s, configuring"
        # The setup script reads IF from its own detection; force ours via env if
        # supported, otherwise fall back to it picking the only up interface.
        if NETCONSOLE_FORCE_IF="$IFACE" "$SETUP" "$REMOTE_IP" "$REMOTE_PORT" "$LOCAL_PORT" >/dev/null 2>&1 \
           || "$SETUP" "$REMOTE_IP" "$REMOTE_PORT" "$LOCAL_PORT" >/dev/null 2>&1; then
            if [ "$(cat /sys/kernel/config/netconsole/target1/enabled 2>/dev/null)" = "1" ]; then
                bound=$(cat /sys/kernel/config/netconsole/target1/dev_name 2>/dev/null)
                log "enabled ok after ${waited}s on $bound -> $REMOTE_IP:$REMOTE_PORT"
                exit 0
            fi
            log "setup ran but target not enabled, retrying"
        else
            log "setup failed on $IFACE at ${waited}s, retrying"
        fi
        tried="$tried $IFACE"
    done
    sleep 1
    waited=$((waited + 1))
done

log "gave up after ${TIMEOUT}s (seen:$tried)"
exit 1
