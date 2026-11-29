#!/bin/sh
# install-collector.sh — run the netconsole collector as a host service.
#
# WHY A SERVICE AND NOT `python3 netconsole_listen.py ... &`
# =========================================================
# The collector must outlive the shell that started it. The whole point of
# netconsole is to record the last lines before a hang, and a hang can happen at
# any hour — including while no interactive session exists. A systemd unit with
# Restart=always keeps the channel open, and the log is appended, never truncated,
# so an earlier incident is not overwritten by a later one.
#
# Run on the COLLECTOR machine (my workstation), not on the target.
#
# Usage: sudo ./install-collector.sh [port] [logfile]
#        sudo ./install-collector.sh --remove

set -eu

PORT="${1:-6666}"
LOG="${2:-/var/log/netconsole-e5010.log}"
SRC="$(dirname "$0")/netconsole_listen.py"

if [ "$(id -u)" -ne 0 ]; then
    echo "must run as root" >&2
    exit 1
fi

if [ "$PORT" = "--remove" ]; then
    systemctl disable --now netconsole-collector.service 2>/dev/null || true
    rm -f /etc/systemd/system/netconsole-collector.service
    systemctl daemon-reload
    echo "removed"
    exit 0
fi

install -m 0755 "$SRC" /usr/local/sbin/netconsole_listen.py

cat > /etc/systemd/system/netconsole-collector.service <<EOF
[Unit]
Description=netconsole collector (kernel console over UDP, port $PORT)
After=network-online.target
Wants=network-online.target

[Service]
Type=simple
ExecStart=/usr/local/sbin/netconsole_listen.py 0.0.0.0 $PORT $LOG
# A dead collector is worse than a noisy one: never give up restarting.
Restart=always
RestartSec=2
# The log is the evidence. Append, never truncate.
StandardOutput=null
StandardError=journal

[Install]
WantedBy=multi-user.target
EOF

touch "$LOG"

systemctl daemon-reload
systemctl enable netconsole-collector.service
systemctl restart netconsole-collector.service
sleep 1
systemctl --no-pager --full status netconsole-collector.service | head -12
echo
echo "log: $LOG"
