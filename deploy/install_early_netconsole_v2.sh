#!/bin/bash
# install_early_netconsole_v2.sh - run with sudo on e5010.
#
# Replaces the waiter with one that does not depend on routing.
set -u
STAMP=$(date +%Y%m%d-%H%M%S)

echo "############ 1. install the route-free script ############"
install -m 0755 /tmp/netconsole-early-config.sh /usr/local/sbin/netconsole-early-config.sh
echo "RESULT installed $(md5sum /usr/local/sbin/netconsole-early-config.sh | cut -d' ' -f1)"

echo
echo "############ 2. point the unit at it ############"
cat > /etc/systemd/system/netconsole-early.service <<'EOF'
[Unit]
Description=netconsole as early as the NIC has carrier
Documentation=file:///usr/local/sbin/netconsole-early-config.sh
# No DefaultDependencies: waiting for network-online.target is what made the
# old channel start at 22 s, which is useless when a boot hangs before that.
DefaultDependencies=no
After=systemd-udevd.service local-fs.target
Wants=systemd-udevd.service
Before=network-pre.target network.target

[Service]
Type=simple
# Must not block boot: systemd marks it started immediately, the script polls
# for carrier in the background and exits on its own.
ExecStart=/usr/local/sbin/netconsole-early-config.sh
TimeoutStartSec=0
Restart=no

[Install]
WantedBy=sysinit.target
EOF
systemctl daemon-reload
systemctl enable netconsole-early.service 2>&1 | tail -1
echo "RESULT unit-pointed"

echo
echo "############ 3. prove it from a cold configfs state ############"
echo 0 > /sys/kernel/config/netconsole/target1/enabled 2>/dev/null || true
rmdir /sys/kernel/config/netconsole/target1 2>/dev/null || true
echo "before: $(ls -d /sys/kernel/config/netconsole/*/ 2>/dev/null || echo none)"
START=$(date +%s%N)
/usr/local/sbin/netconsole-early-config.sh
RC=$?
END=$(date +%s%N)
MS=$(( (END - START) / 1000000 ))
echo "script rc=$RC in ${MS} ms"
echo "after : $(ls -d /sys/kernel/config/netconsole/*/ 2>/dev/null || echo none)"
cat /sys/kernel/config/netconsole/target1/enabled /sys/kernel/config/netconsole/target1/dev_name 2>&1
if [ "$(cat /sys/kernel/config/netconsole/target1/enabled 2>/dev/null)" = "1" ]; then
    echo "RESULT cold-start          OK   enabled in ${MS} ms"
else
    echo "RESULT cold-start          FAIL"; exit 1
fi

echo
echo "############ 4. marker through the new channel ############"
M="V2-CHANNEL-$STAMP"
echo "$M" > /dev/kmsg
sleep 3
echo "marker: $M"

echo
echo "############ 5. units that will run at boot ############"
systemctl list-unit-files 'netconsole*' --no-legend
echo "early: $(systemctl is-enabled netconsole-early)"
echo "late : $(systemctl is-enabled netconsole-udp 2>&1)"
echo "RESULT v2-ready"
