#!/bin/sh
# install-netconsole.sh — make the netconsole channel survive a reboot.
#
# WHAT THIS INSTALLS
# ==================
#   /usr/local/sbin/setup-netconsole.sh   the configfs writer (this repo)
#   /etc/netconsole.conf                  collector address, environment file
#   /etc/systemd/system/netconsole-udp.service
#   /etc/sysctl.d/60-netconsole-loglevel.conf
#
# WHY A SYSTEMD UNIT AND NOT THE KERNEL CMDLINE
# =============================================
# The classic route is `netconsole=6666@<local_ip>/<iface>,6666@<remote_ip>/<remote_mac>`
# on the kernel command line. It does not work cleanly on this machine:
#
#   - via-rhine (the 192.168.178.x NIC) is built as a MODULE, not built in. The
#     cmdline form is only parsed when the netconsole module initialises, and
#     if that happens before via-rhine has probed, the target stays unconfigured
#     with no error anywhere except a line in dmesg.
#   - a wrong MAC in the parameter list is accepted and silently ignored, which
#     is exactly how the first attempt failed.
#
# The unit runs after network-online.target, uses the configfs interface, and
# reads every field back before enabling. The channel it produces is pure
# netpoll, so once it is up it keeps working when userspace is gone — which is
# the entire point. What it does NOT cover is the first seconds of boot; if that
# ever matters, add the cmdline form as a belt-and-braces second target.
#
# Usage: sudo ./install-netconsole.sh <remote_ip> [remote_port] [local_port]
#        sudo ./install-netconsole.sh --remove

set -eu

REMOTE_IP="${1:?usage: $0 <remote_ip> [remote_port] [local_port]}"

if [ "$(id -u)" -ne 0 ]; then
    echo "must run as root" >&2
    exit 1
fi

if [ "$REMOTE_IP" = "--remove" ]; then
    systemctl disable --now netconsole-udp.service 2>/dev/null || true
    rm -f /etc/systemd/system/netconsole-udp.service /etc/netconsole.conf \
          /etc/sysctl.d/60-netconsole-loglevel.conf
    /usr/local/sbin/setup-netconsole.sh --off || true
    systemctl daemon-reload
    echo "removed"
    exit 0
fi

REMOTE_PORT="${2:-6666}"
LOCAL_PORT="${3:-6665}"
SRC="$(dirname "$0")/setup-netconsole.sh"

install -m 0755 "$SRC" /usr/local/sbin/setup-netconsole.sh

cat > /etc/netconsole.conf <<EOF
# Collector for kernel console over UDP. Read by netconsole-udp.service.
REMOTE_IP=$REMOTE_IP
REMOTE_PORT=$REMOTE_PORT
LOCAL_PORT=$LOCAL_PORT
EOF

cat > /etc/systemd/system/netconsole-udp.service <<'EOF'
[Unit]
Description=Kernel console over UDP (netconsole, configfs)
Documentation=file:///usr/local/sbin/setup-netconsole.sh
# The NIC must be up and addressed before netpoll can bind to it.
After=network-online.target
Wants=network-online.target

[Service]
Type=oneshot
RemainAfterExit=yes
EnvironmentFile=/etc/netconsole.conf
# No ExecStartPre sleep: the unit is ordered after network-online, and
# setup-netconsole.sh exits non-zero rather than lying if a field mismatches.
ExecStart=/usr/local/sbin/setup-netconsole.sh ${REMOTE_IP} ${REMOTE_PORT} ${LOCAL_PORT}
ExecStop=/usr/local/sbin/setup-netconsole.sh --off
# If it fails, say so once and let the boot continue: a machine without
# netconsole is still a working machine, and a boot loop helps nobody.
SuccessExitStatus=0 1 2 3 4

[Install]
WantedBy=multi-user.target
EOF

# netconsole is a console: level-4 lines never reach it at the default
# console_loglevel. 7 forwards warnings, errors, oops and panic.
cat > /etc/sysctl.d/60-netconsole-loglevel.conf <<'EOF'
# netconsole only receives what a console would print. Keep the console level
# high enough that warnings (4) and errors (3) actually go out, and keep the
# default message level at 4 so dmesg output is not swamped.
kernel.printk = 7 4 1 7
EOF
sysctl -q -p /etc/sysctl.d/60-netconsole-loglevel.conf

systemctl daemon-reload
systemctl enable netconsole-udp.service
systemctl restart netconsole-udp.service || true
sleep 1
systemctl --no-pager --full status netconsole-udp.service | head -20
echo
/usr/local/sbin/setup-netconsole.sh --status
