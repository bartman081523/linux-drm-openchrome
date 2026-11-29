#!/bin/bash
# Recover the VIA Rhine NIC (enp0s18) which lost its link during the systemd
# reload of the upgrade. Reversible: the module is unloaded and reloaded.
#
# netconsole is loaded and bound to enp0s18, which makes the module unloadable
# (refcount 2). netconsole is not needed while we are reachable over WLAN, so it
# is unloaded first and restored afterwards with the exact original parameters.
set -u

echo "=== 1. capture netconsole config before touching it ==="
CFG=$(ls -d /sys/kernel/config/netconsole/*/ 2>/dev/null | head -1)
SAVED=/root/netconsole-params-$(date +%Y%m%d-%H%M%S).txt
if [ -n "$CFG" ]; then
    {
        echo "dev_name=$(cat "$CFG/dev_name" 2>/dev/null)"
        echo "local_port=$(cat "$CFG/local_port" 2>/dev/null)"
        echo "local_ip=$(cat "$CFG/local_ip" 2>/dev/null)"
        echo "remote_port=$(cat "$CFG/remote_port" 2>/dev/null)"
        echo "remote_ip=$(cat "$CFG/remote_ip" 2>/dev/null)"
        echo "remote_mac=$(cat "$CFG/remote_mac" 2>/dev/null)"
    } | tee "$SAVED"
else
    echo "no configfs entry found"
fi
echo "saved to $SAVED"

echo
echo "=== 2. refcounts before ==="
lsmod | grep -E 'via_rhine|netconsole'

echo
echo "=== 3. unload netconsole, then the NIC driver ==="
modprobe -r netconsole 2>&1; echo "rmmod netconsole rc=$?"
modprobe -r via_rhine 2>&1; echo "rmmod via_rhine rc=$?"
lsmod | grep -E 'via_rhine|netconsole' || echo "both gone"

echo
echo "=== 4. reload the driver (fresh PHY reset) ==="
modprobe via_rhine 2>&1; echo "modprobe rc=$?"
sleep 6
ip -br link show enp0s18
echo "carrier=$(cat /sys/class/net/enp0s18/carrier 2>&1) operstate=$(cat /sys/class/net/enp0s18/operstate 2>&1)"

echo
echo "=== 5. let NetworkManager bind the static profile ==="
nmcli device connect enp0s18 2>&1
sleep 8
ip -br addr show enp0s18
ip -br link show enp0s18

echo
echo "=== 6. restore netconsole on enp0s18, exactly as before ==="
if [ -f "$SAVED" ]; then
    DEV=$(sed -n 's/^dev_name=//p' "$SAVED")
    LP=$(sed -n 's/^local_port=//p' "$SAVED")
    LIP=$(sed -n 's/^local_ip=//p' "$SAVED")
    RP=$(sed -n 's/^remote_port=//p' "$SAVED")
    RIP=$(sed -n 's/^remote_ip=//p' "$SAVED")
    RMAC=$(sed -n 's/^remote_mac=//p' "$SAVED")
    if [ -n "$RIP" ] && [ -n "$RMAC" ]; then
        modprobe netconsole "netconsole=$LP@$LIP/$DEV,$RP@$RIP/$RMAC" 2>&1
        echo "netconsole relaunched with $LP@$LIP/$DEV -> $RP@$RIP/$RMAC"
    fi
fi
lsmod | grep netconsole || echo "netconsole not loaded"

echo
echo "=== 7. result ==="
CARRIER=$(cat /sys/class/net/enp0s18/carrier 2>/dev/null || echo n/a)
echo "carrier=$CARRIER"
if [ "$CARRIER" = "1" ]; then
    echo "RESULT nic-link UP"
    ip -br addr show enp0s18
else
    echo "RESULT nic-link STILL-DOWN (carrier=$CARRIER) -> cable or switch port"
fi
