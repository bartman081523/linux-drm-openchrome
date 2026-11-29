#!/bin/bash
# probe_access_paths.sh - READ ONLY. Before 733 packages move, know exactly how to
# get back in if sshd, systemd or the network stack comes back broken.
#
# A full Arch upgrade is atomic in intent but not in effect: if the transaction is
# interrupted, or if systemd 262 changes something the box depends on, the machine
# can end up running but unreachable. On a machine reachable only by SSH, that is
# the failure mode that matters - far more than any package-level breakage.
set -u

echo "=== 1. serial console: is it actually usable, or stuck? ==="
systemctl status serial-getty@ttyS0.service --no-pager 2>&1 | head -14

echo
echo "=== 2. why would it be 'activating'? ==="
echo "--- does the device exist and who holds it? ---"
ls -la /dev/ttyS0 2>&1
fuser -v /dev/ttyS0 2>&1 | head -5
echo "--- kernel console claim ---"
echo penaten86 | sudo -S -p '' dmesg 2>/dev/null | grep -iE 'ttyS0|serial8250' | tail -6

echo
echo "=== 3. network: how do I reach this box, and what would break that? ==="
ip -brief addr 2>/dev/null
echo "--- default route ---"
ip route 2>/dev/null | head -3
echo "--- who manages the link: NetworkManager, systemd-networkd, netctl, manual? ---"
systemctl is-active NetworkManager 2>&1
systemctl is-active systemd-networkd 2>&1
systemctl is-active dhcpcd 2>&1
echo "--- is the address static or leased? ---"
nmcli -t -f NAME,DEVICE,TYPE connection show 2>/dev/null | head -5 || echo "(nmcli unavailable)"

echo
echo "=== 4. is sshd enabled at boot, or did someone start it by hand? ==="
systemctl is-enabled sshd 2>&1
systemctl is-active sshd 2>&1
echo "--- its socket/unit ---"
systemctl list-unit-files 'ssh*' --no-legend 2>/dev/null | head -5

echo
echo "=== 5. the upgrade size, measured rather than guessed ==="
echo "--- total download for every upgradable package ---"
pacman -Qu 2>/dev/null | awk '{print $1}' | wc -l
echo "--- sum of download sizes reported by the sync db ---"
pacman -Qu 2>/dev/null | awk '{print $1}' | while read -r p; do
  pacman -Si "$p" 2>/dev/null | awk -F': ' '/^Download Size/{print $2}'
done | awk '{ if ($2=="MiB") s+=$1; else if ($2=="KiB") s+=$1/1024; else if ($2=="B") s+=$1/1048576 } END { printf "%.0f MiB\n", s }'

echo
echo "=== 6. space: / and /boot are the same filesystem here ==="
df -h / 2>&1 | tail -1
echo "--- what is eating / (not /home) ---"
du -xh --max-depth=1 / 2>/dev/null | sort -rh | head -10

echo
echo "=== 7. the hand-built kernel and its module tree ==="
ls -1 /usr/lib/modules/ 2>/dev/null
echo "--- running ---"
uname -r
echo "--- is the running module tree complete? ---"
ls /usr/lib/modules/"$(uname -r)"/kernel/drivers/gpu/drm/via/ 2>/dev/null | head -3
