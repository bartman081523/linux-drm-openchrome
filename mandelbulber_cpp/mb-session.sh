#!/bin/sh
# mb-session.sh — put the machine into audio/visual mode for a rendering session.
#
# WHY THIS EXISTS
# ===============
# e5010 has two 2.2 GHz cores and one screen. Three things compete for them:
#
#   e5010-motion.service   the webcam recorder, ~60% of one core continuously
#   accounts-daemon        spins on /var/log/wtmp when that file grows
#   the renderer itself    wants both cores
#
# Measured on this machine, 6 frames each, exp 1:
#
#                        threads=1   threads=2
#   320x200                2.39 fps     4.76 fps
#   480x300                0.95         1.84
#   640x400                0.49         0.99
#   900x560                  -          0.46
#
# With the camera service holding a core, two threads were SLOWER than one
# (0.94 fps against 2.01 at 320x200) - which is why run.sh used to default to a
# single thread. With it stopped, two threads are a clean 2x. That is the whole
# reason this script exists.
#
# WHAT IT DOES NOT DO
# ===================
# It does not disable the camera service on boot. `systemctl stop` leaves the
# enable symlink alone, so a reboot brings the camera back - which is the right
# default for a machine that is also a motion sensor. Use --camera-off only for
# the duration of a session.
#
# Usage:
#   sudo ./mb-session.sh start      stop camera, keep screen on, ready to render
#   sudo ./mb-session.sh status     show what is running and what is free
#   sudo ./mb-session.sh stop       bring the camera back
#
# Note: the camera service is a USER unit (it runs as julian with access to
# /dev/video0), so it is addressed through the user instance of systemd.

set -eu

ME=$(id -un)
AS_USER() {
    su - "$ME" -c "$1"
}

case "${1:-status}" in
start)
    echo "--- stopping the webcam recorder (autostart stays enabled) ---"
    AS_USER "systemctl --user stop e5010-motion.service" || true
    sleep 2
    AS_USER "systemctl --user is-active e5010-motion.service" || echo "  camera: stopped"

    echo "--- clearing the wtmp spin in accounts-daemon ---"
    # accounts-daemon takes an fcntl lock on /var/log/wtmp on every session
    # query. When that file has grown to tens of MiB - which it had, 39 MiB for
    # 81 sessions - the lock path dominates and the daemon burns a core in
    # fcntl_setlk. Rotating it dropped measured CPU from 53% to 0.0%.
    SIZE=$(stat -c %s /var/log/wtmp 2>/dev/null || echo 0)
    if [ "$SIZE" -gt 1048576 ]; then
        logrotate -f /etc/logrotate.conf 2>/dev/null || true
        systemctl restart accounts-daemon.service 2>/dev/null || true
        echo "  wtmp was $((SIZE / 1048576)) MiB, rotated"
    else
        echo "  wtmp is ${SIZE} bytes, nothing to do"
    fi

    echo "--- audio ready ---"
    echo 0 > /sys/module/snd_hda_intel/parameters/power_save 2>/dev/null || true
    echo 0 > /sys/module/snd_hda_intel/parameters/power_save_controller 2>/dev/null || true
    amixer -c 0 sset Master unmute 100%  >/dev/null 2>&1 || true
    amixer -c 0 sset Speaker unmute 100% >/dev/null 2>&1 || true
    echo "  master/speaker unmuted, power_save=0"

    echo "--- start the renderer ---"
    echo "  as julian: DISPLAY=:0 setsid nohup $HOME/mandelbulber/run.sh &"
    ;;

stop)
    echo "--- restoring the camera ---"
    AS_USER "systemctl --user start e5010-motion.service" || true
    sleep 2
    AS_USER "systemctl --user is-active e5010-motion.service"
    echo "  note: the renderer now contends for a core again; MB_THREADS=1 is"
    echo "        the better default in that state (measured 2.01 vs 0.94 fps)."
    ;;

status)
    echo "cores        : $(nproc)"
    echo "load         : $(cat /proc/loadavg)"
    echo -n "camera       : "; AS_USER "systemctl --user is-active e5010-motion.service" 2>/dev/null || echo inactive
    echo -n "accounts-dmn : "; ps -o pcpu= -C accounts-daemon 2>/dev/null | tr -d ' ' || echo n/a
    echo "  (this is a lifetime average; use top for the instantaneous value)"
    echo -n "renderer     : "; pgrep -a mb_soft || echo "not running"
    echo -n "audio power  : "; cat /sys/module/snd_hda_intel/parameters/power_save 2>/dev/null || echo n/a
    echo -n "master       : "; amixer -c 0 sget Master 2>/dev/null | sed -n 's/.*Mono: *//p' || echo n/a
    ;;
*)
    echo "usage: $0 {start|stop|status}" >&2
    exit 2
    ;;
esac
