#!/bin/sh
# run-3d-attempt.sh — guarded 3D engine experiment.
#
# Contract: this script may cost at most one automatic reboot.
#
# Safety net in force (verified working on this machine, see
# /etc/sysctl.d/99-via-safety-net.conf):
#   hung_task_panic=1, hung_task_timeout_secs=60  -> a task wedged in D-state
#                                                    panics after 60 s
#   panic=15                                      -> the machine reboots itself
#                                                    instead of waiting forever
#   hardlockup_panic=1                            -> NMI watchdog catches a
#                                                    dead CPU without scheduling
#
# This was proven end-to-end: a controlled `sysrq c` panic rebooted the box
# unattended, uptime came back at 25 s.
#
# Procedure:
#   1. record the boot id so a reboot is detectable afterwards
#   2. stop the display manager so nothing else owns the device
#   3. run the probe detached, with a hard timeout
#   4. restore the display manager
#
# Output goes to /var/log/via3d-attempt.log so a hang still leaves the last
# completed step on disk.

set -u

LOG=/var/log/via3d-attempt.log
BIN=/tmp/via3d_test
TIMEOUT=75

if [ "$(id -u)" -ne 0 ]; then
    echo "must run as root" >&2
    exit 1
fi

: > "$LOG"
exec >>"$LOG" 2>&1

echo "==============================================================="
echo "attempt start $(date -Is)"
echo "boot_id before : $(cat /proc/sys/kernel/random/boot_id)"
echo "==============================================================="

# 1. State before touching anything.
echo "--- safety net ---"
for f in hardlockup_panic hung_task_panic hung_task_timeout_secs panic; do
    echo "  $f = $(cat /proc/sys/kernel/$f 2>/dev/null)"
done

echo "--- engine state before ---"
"$BIN" 2>&1 | sed -n '1,12p'

# 2. Quiesce the display. This is the step that was missing on both previous
#    attempts: they ran with X owning the device.
echo "--- stopping lightdm ---"
systemctl stop lightdm
sleep 2
echo "  Xorg processes: $(pgrep -c Xorg 2>/dev/null || echo 0)"

# 3. Run the probe. It writes step markers to its own log as it goes.
echo "--- probe: init + one solid rect ---"
timeout "$TIMEOUT" "$BIN" --allow-engine-init
RC=$?
echo "--- probe rc=$RC (124 = timed out) ---"

# 4. Restore the display before anything else, so the machine is usable even
#    if the probe reported a problem.
echo "--- restarting lightdm ---"
systemctl start lightdm

echo "attempt end $(date -Is)  rc=$RC"
echo "boot_id after  : $(cat /proc/sys/kernel/random/boot_id)"
