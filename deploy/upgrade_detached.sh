#!/bin/bash
# upgrade_detached.sh - the actual upgrade, run with sudo, detached from SSH.
#
# SPACE ARITHMETIC (why the cache has to go)
# ==========================================
#   free on /           3.5 GiB
#   full transaction    2167 MiB download, then unpacked on top
#   → download alone would leave ~1.4 GiB free, then 769 packages unpack into it.
#     That does not fit, and running out mid-unpack is precisely how a system ends
#     up with packages from two snapshots - the state we are repairing.
#
#   pacman cache        1.9 GiB, of which the installed versions are the only
#                       useful part for a downgrade, and the critical ones are
#                       already copied to /root/upgrade-backup-*.
#
# So the cache is cleared. The honest cost: after this, a full offline downgrade
# is no longer possible for packages whose arard versions were only in the cache.
# The critical set (glibc, systemd, pacman, coreutils, util-linux, openssl) is
# preserved on disk, and sudo/bash only move by patch level (1.9.17.p2-2 -> -7,
# 5.3.9 -> 5.3.20), so the ABI they expose does not change.
#
# WHY DETACHED FROM SSH
# =====================
# The transaction replaces systemd, glibc, sudo and pacman while they run. Any of
# those can drop the SSH session. A pacman killed halfway is the exact failure
# mode this whole exercise exists to avoid, so the transaction runs under setsid
# and keeps its log on disk no matter what the network does.
set -u

LOG=/root/upgrade-$(date +%Y%m%d-%H%M%S).log
echo "$LOG" > /root/last-upgrade-log

exec >"$LOG" 2>&1
echo "############################################################"
echo "# e5010 full system upgrade   $(date -Is)"
echo "############################################################"

echo
echo "=== 0. stop the renderer: it holds old libc/libpulse mappings ==="
pkill -x mb_soft 2>/dev/null && echo "mb_soft stopped" || echo "mb_soft was not running"
sleep 2

echo
echo "=== 1. space before ==="
df -h /
du -sh /var/cache/pacman/pkg

echo
echo "=== 2. keep the critical rollback packages in our own directory ==="
BK=$(ls -d /root/upgrade-backup-* 2>/dev/null | tail -1)
echo "backup dir: ${BK:-none}"
ls -1 "${BK:-/root}" 2>/dev/null | head -20

echo
echo "=== 3. clear the pacman cache (the 1.9 GiB) ==="
pacman -Scc --noconfirm 2>&1 | tail -3
df -h /

echo
echo "=== 4. record the exact plan ==="
STAMP=$(date +%Y%m%d-%H%M%S)
BK2=/root/upgrade-plan-$STAMP
mkdir -p "$BK2"
pacman -Q > "$BK2/versions-before.txt"
pacman -Su --print-format '%v %n' 2>/dev/null | sort > "$BK2/plan.txt"
echo "packages: $(wc -l < "$BK2/plan.txt")"
echo "--- headline entries ---"
grep -E ' (glibc|systemd|pacman|sudo|openssl|bash|coreutils|util-linux|flashrom|xorg-server|mesa)$' "$BK2/plan.txt"

echo
echo "=== 5. sync + upgrade, one transaction ==="
START=$(date +%s)
pacman -Syu --noconfirm --needed
RC=$?
END=$(date +%s)
echo
echo "### pacman exit: $RC   elapsed: $((END-START)) s"

echo
echo "=== 6. verify from inside this session (SSH may already be gone) ==="
echo "--- dependency graph ---"
pacman -Dk 2>&1 | head -10
echo "--- flashrom ---"
command -v flashrom && flashrom --version 2>&1 | head -2
echo "--- tools that had to survive ---"
for b in pacman sudo systemctl ssh bash; do
  printf '%-12s ' "$b"
  if command -v "$b" >/dev/null 2>&1; then "$b" --version 2>&1 | head -1; else echo MISSING; fi
done
echo "--- sonames ---"
ls -la /usr/lib/libcrypto.so* /usr/lib/libssl.so* 2>/dev/null
echo "--- kernel and its modules (must be untouched) ---"
uname -r
ls -d /usr/lib/modules/"$(uname -r)" 2>/dev/null
echo "--- space after ---"
df -h /

echo
echo "############################################################"
echo "# DONE exit=$RC"
echo "############################################################"
