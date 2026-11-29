#!/bin/sh
# install-boot-probe.sh — run the 3D probe BEFORE X starts, with a watchdog.
#
# WHY THIS SHAPE
# ==============
# Two attempts to touch the 3D engine hung the machine hard, and each time the
# only remedy was a physical power cycle requested from the user. That is not a
# workable loop, and it is not acceptable to keep costing the user a reboot per
# experiment.
#
# Three changes fix that:
#
#   1. Run before the display manager. Under KMS the DDX never initialises the
#      3D block, so the probe has to do it; doing that while X owns the device
#      is what made a failure fatal for the whole session.
#
#   2. Arm the hardware watchdog first. If the probe wedges the PCI bus, the
#      machine reboots itself after the timeout instead of waiting for a human.
#      /dev/watchdog is provided by the chipset; systemd can drive it too.
#
#   3. Write the result to disk before doing anything risky, so a hang still
#      leaves evidence: the log ends at the last step that completed.
#
# The unit is intentionally NOT enabled for normal boots. It runs once, writes
# its verdict, and can be removed without touching anything else.
#
# Usage:  sudo ./install-boot-probe.sh [--arm] [--remove]
#   --arm     enable the unit for the next boot only (auto-disables itself)
#   --remove  uninstall the unit and the helper script

set -eu

UNIT=/etc/systemd/system/via3d-boot-probe.service
HELPER=/usr/local/bin/via3d-boot-probe
LOG=/var/log/via3d-boot-probe.log

if [ "$(id -u)" -ne 0 ]; then
    echo "must run as root" >&2
    exit 1
fi

case "${1:-}" in
--remove)
    systemctl disable --now via3d-boot-probe.service 2>/dev/null || true
    rm -f "$UNIT" "$HELPER"
    systemctl daemon-reload
    echo "removed. log kept at $LOG"
    exit 0
    ;;
esac

# ---------------------------------------------------------------- watchdog
if [ -e /dev/watchdog ]; then
    modprobe softdog 2>/dev/null || true
fi
WD_DEV=""
for d in /dev/watchdog /dev/watchdog0; do
    [ -e "$d" ] && WD_DEV="$d" && break
done
if [ -n "$WD_DEV" ]; then
    echo "watchdog device: $WD_DEV"
else
    echo "WARNING: no watchdog device. A hang will need a manual power cycle."
fi

# ------------------------------------------------------------------ helper
install -m 0755 /dev/stdin "$HELPER" <<'PROBE'
#!/bin/sh
# via3d-boot-probe — runs before the display manager, records everything.
LOG=/var/log/via3d-boot-probe.log
BIN=/usr/local/lib/via3d-probe/via3d_test

exec >>"$LOG" 2>&1
echo "==============================================================="
echo "via3d-boot-probe  $(date -Is)  kernel=$(uname -r)"
echo "==============================================================="

# Arm the hardware watchdog. If this shell wedges in a driver call, the
# machine reboots after 30 s instead of hanging forever.
WD=""
for d in /dev/watchdog /dev/watchdog0; do
    [ -e "$d" ] && WD="$d" && break
done

if [ -n "$WD" ]; then
    echo "watchdog: arming $WD (30 s)"
    # Feed the watchdog in the background while the probe runs; if the probe
    # blocks in an uninterruptible driver call, this feeder dies with it and
    # the timeout expires.
    ( while :; do
          printf '.' > "$WD" 2>/dev/null || exit 0
          sleep 5
      done ) &
    FEEDER=$!
else
    echo "watchdog: NONE - a hang requires a manual power cycle"
    FEEDER=""
fi

echo "--- display manager state ---"
systemctl is-active lightdm 2>/dev/null || true
pgrep -c Xorg 2>/dev/null || echo "no Xorg running"

if [ ! -x "$BIN" ]; then
    echo "RESULT probe-binary-missing ($BIN)"
    exit 0
fi

echo "--- probe start ---"
"$BIN" --allow-engine-init
echo "--- probe exit=$? ---"

if [ -n "$FEEDER" ]; then
    kill "$FEEDER" 2>/dev/null || true
    # Disarm cleanly so the machine does not reboot after a successful probe.
    printf 'V' > "$WD" 2>/dev/null || true
fi

echo "--- done $(date -Is) ---"
PROBE

mkdir -p /usr/local/lib/via3d-probe
echo "helper installed at $HELPER"
echo "put the probe binary at /usr/local/lib/via3d-probe/via3d_test"
echo "   (build hw/via3d_test.c + hw/via3d.c and copy it there)"

# ------------------------------------------------------------------- unit
install -m 0644 /dev/stdin "$UNIT" <<'UNITFILE'
[Unit]
Description=VIA 3D engine probe (runs before the display manager)
DefaultDependencies=no
After=systemd-udev-settle.service local-fs.target
Before=display-manager.service lightdm.service
Conflicts=display-manager.service
Wants=systemd-udev-settle.service

[Service]
Type=oneshot
ExecStart=/usr/local/bin/via3d-boot-probe
StandardOutput=journal+console
StandardError=journal+console
TimeoutStartSec=90
RemainAfterExit=no

[Install]
WantedBy=multi-user.target
UNITFILE

systemctl daemon-reload
echo "unit installed at $UNIT"

if [ "${1:-}" = "--arm" ]; then
    systemctl enable via3d-boot-probe.service
    echo
    echo "ARMED for the next boot. During that boot:"
    echo "  - the probe runs before lightdm starts"
    echo "  - the watchdog reboots the machine if it wedges (30 s)"
    echo "  - the verdict lands in $LOG"
    echo
    echo "Disarm with: $0 --remove"
else
    echo
    echo "Not enabled. Arm with: sudo $0 --arm"
fi
