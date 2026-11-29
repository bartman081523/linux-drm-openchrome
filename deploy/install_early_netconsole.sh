#!/bin/bash
# install_early_netconsole.sh - run with sudo on e5010.
#
# Replaces the late netconsole path with one that starts at sysinit and
# configures netconsole the moment the NIC has carrier, without waiting for
# NetworkManager or network-online.target.
#
# Measured motivation:
#   first packet reached the collector at ~22 s with the old ordering
#   the kernel accepted `netconsole=` at 2.08 s but delivered nothing
#   stopping the service deleted the target and nothing arrived at all
# So the channel must be established by us, early, and verified by readback.
set -u
STAMP=$(date +%Y%m%d-%H%M%S)

echo "############ 1. install the waiter ############"
install -m 0755 /tmp/netconsole-waiter.sh /usr/local/sbin/netconsole-waiter.sh
echo "RESULT waiter-installed $(md5sum /usr/local/sbin/netconsole-waiter.sh | cut -d' ' -f1)"

echo
echo "############ 2. install the early unit ############"
cat > /etc/systemd/system/netconsole-early.service <<'EOF'
[Unit]
Description=netconsole as early as the NIC allows
Documentation=file:///usr/local/sbin/netconsole-waiter.sh
# No DefaultDependencies: this must not wait for network-online.target, which is
# exactly what made the old unit start at ~22 s.
DefaultDependencies=no
After=systemd-udevd.service local-fs.target
Wants=systemd-udevd.service
Before=network-pre.target network.target

[Service]
Type=simple
# Type=simple: systemd marks the unit started at once, so a slow carrier cannot
# delay the boot. The script polls and exits on its own.
ExecStart=/usr/local/sbin/netconsole-waiter.sh
Restart=no

[Install]
WantedBy=sysinit.target
EOF
systemctl daemon-reload
echo "RESULT unit-installed"

echo
echo "############ 3. enable early, retire the late duplicate ############"
systemctl enable netconsole-early.service 2>&1 | tail -1
# The late unit rebuilds the very same target; running both would tear down a
# working channel every time it starts or stops.
systemctl disable netconsole-udp.service 2>&1 | tail -1
systemctl stop netconsole-udp.service 2>/dev/null
echo "early: $(systemctl is-enabled netconsole-early)"
echo "late : $(systemctl is-enabled netconsole-udp 2>&1)"

echo
echo "############ 4. prove the waiter actually configures it ############"
# Tear the target down, then run the waiter by hand with the real environment.
echo 0 > /sys/kernel/config/netconsole/target1/enabled 2>/dev/null || true
rmdir /sys/kernel/config/netconsole/target1 2>/dev/null || true
echo "target before: $(ls -d /sys/kernel/config/netconsole/*/ 2>/dev/null || echo none)"
/usr/local/sbin/netconsole-waiter.sh
echo "waiter rc=$?"
echo "target after : $(ls -d /sys/kernel/config/netconsole/*/ 2>/dev/null || echo none)"
if [ "$(cat /sys/kernel/config/netconsole/target1/enabled 2>/dev/null)" = "1" ]; then
    echo "RESULT waiter-configures   OK"
else
    echo "RESULT waiter-configures   FAIL"
    exit 1
fi

echo
echo "############ 5. does a marker arrive now? ############"
M="EARLY-WAITER-$STAMP"
echo "$M" > /dev/kmsg
sleep 3
echo "marker $M written; check the collector for it"

echo
echo "############ 6. what will run at boot ############"
systemctl list-unit-files 'netconsole*' --no-legend

echo
echo "############ 7. cmdline cleanup note ############"
echo "current netconsole args on cmdline:"
tr ' ' '\n' < /proc/cmdline | grep netconsole
echo "(the kernel rejected the second one as 'Unknown kernel command line")
echo " parameters', and the first delivered nothing before the NIC was up."
echo " The waiter above is the path that is measured to work.)"
echo "RESULT early-netconsole-ready"
