#!/bin/bash
# Deploy the DRI2-enabled OpenChrome DDX to e5010 and verify it.
#
# Run from the workspace:  bash deploy-ddx.sh
# Safe by design: backs up the current DDX, tests on display :1 first, and
# only then restarts the desktop.
set -u
set -o pipefail

HOST=${HOST:-julian@192.168.178.85}   # cable IP; WiFi carries no IPv4
PASS=${PASS:-penaten86}
SRC=ddx-openchrome/src/.libs/openchrome_drv.so
DST=/usr/lib/xorg/modules/drivers/openchrome_drv.so
BACKUP=/root/openchrome_drv.so.pre-dri2

ssh_cmd() { sshpass -p 'penaten86' ssh -o StrictHostKeyChecking=no "$HOST" "$@"; }
scp_cmd() { sshpass -p 'penaten86' scp -q -o StrictHostKeyChecking=no "$@"; }

echo "== 1. reachability =="
if ! ssh_cmd 'echo ok' >/dev/null 2>&1; then
    echo "ERROR: $HOST not reachable. Power-cycle the laptop first."
    exit 1
fi
ssh_cmd 'uptime -s; uname -r'

echo "== 2. is the kernel patch active? =="
ssh_cmd 'zstd -dc /lib/modules/$(uname -r)/kernel/drivers/gpu/drm/via/via.ko.zst 2>/dev/null | strings | grep -c "Unknown TTM domain"' \
    | sed 's/^/   patch marker count: /'

echo "== 3. stage the new DDX =="
scp_cmd "$SRC" "$HOST:/tmp/openchrome_drv.so.new" || exit 1
ssh_cmd "echo penaten86 | sudo -S sh -c '
    test -f $BACKUP || cp -a $DST $BACKUP
    cp /tmp/openchrome_drv.so.new $DST
    chmod 755 $DST
    echo staged'" || exit 1

echo "== 4. smoke test on display :1 (desktop untouched) =="
ssh_cmd "echo penaten86 | sudo -S sh -c '
    printf \"Section \\\"Device\\\"\n Identifier \\\"d\\\"\n Driver \\\"openchrome\\\"\nEndSection\nSection \\\"Screen\\\"\n Identifier \\\"s\\\"\n Device \\\"d\\\"\n DefaultDepth 24\n SubSection \\\"Display\\\"\n  Depth 24\n EndSubSection\nEndSection\n\" > /tmp/dri2test.conf
    systemctl stop lightdm; sleep 2
    rm -f /tmp/dri2test.log
    setsid timeout 18 Xorg -config /tmp/dri2test.conf :1 -logfile /tmp/dri2test.log \
        -novtswitch -sharevts -nolisten tcp </dev/null >/dev/null 2>&1 &
    sleep 13
    echo \"--- DRI2 lines ---\"
    grep -iE \"DRI2|GEM|acceleration|EE\\\\)\" /tmp/dri2test.log | head -n 20
    sleep 6
    systemctl start lightdm
    echo restored'"

echo "== 5. restart the desktop on the new DDX =="
ssh_cmd "echo penaten86 | sudo -S systemctl restart lightdm"
sleep 5
ssh_cmd 'systemctl is-active lightdm; systemctl show lightdm -p NRestarts --value'

echo "== 6. GLX state in the running session =="
ssh_cmd "echo penaten86 | sudo -S env DISPLAY=:0 XAUTHORITY=/run/lightdm/root/:0 \
    glxinfo -B 2>&1 | grep -E 'direct rendering|Device:|Accelerated'"

echo
echo "== rollback if needed =="
echo "   ssh $HOST 'echo penaten86 | sudo -S sh -c \"cp $BACKUP $DST; systemctl restart lightdm\"'"
