#!/bin/bash
# run_full_upgrade.sh - run on the TARGET with sudo, DETACHED.
#
# WHY DETACHED
# ============
# This is the single most important design decision in this script. The upgrade
# replaces systemd, glibc, sudo and pacman itself. Any of those can drop the SSH
# session mid-transaction. A pacman killed halfway leaves exactly the state we are
# trying to repair - a system whose packages come from two different snapshots.
#
# So the transaction runs under setsid with its output on disk, and the SSH
# connection is only a spectator. If it dies, the upgrade finishes anyway.
#
# WHY --noconfirm AND NOT --force
#   -Syu is the supported operation. --noconfirm only suppresses questions about
#   the plan, which the earlier dry run already showed: 769 packages, no removals
#   that matter. --overwrite/--force would paper over file conflicts, which is
#   the opposite of what is wanted.
#
# ORDER MATTERS
#   1. free space (journal, stale cache) - done, but checked again here
#   2. record state + the exact package list being installed, from the output
#   3. sync + upgrade in one transaction
#   4. verify from inside the script, because the SSH client may be gone
set -u

LOG=/root/upgrade-$(date +%Y%m%d-%H%M%S).log
STAMP=$(date +%Y%m%d-%H%M%S)

exec > >(tee -a "$LOG") 2>&1
echo "############################################################"
echo "# e5010 full system upgrade   $STAMP"
echo "# log: $LOG"
echo "############################################################"

echo
echo "=== 0. space, before ==="
df -h /
free -m | head -2

echo
echo "=== 1. record state ==="
BK=/root/upgrade-backup-$STAMP
mkdir -p "$BK"
pacman -Q          > "$BK/versions-before.txt"
pacman -Qqe        > "$BK/explicit-before.txt"
pacman -Qdt        > "$BK/orphans-before.txt" 2>/dev/null || true
cp -a /etc/pacman.conf "$BK/" 2>/dev/null
cp -a /etc/default/grub "$BK/" 2>/dev/null
cp -a /etc/mkinitcpio.conf "$BK/" 2>/dev/null
echo "recorded in $BK"

echo
echo "=== 2. sync databases ==="
# This is the one place -Sy is correct: it is immediately followed by -u in the
# same transaction. A bare -Sy is what breaks rolling releases; -Syu is what fixes
# them.
pacman -Sy 2>&1 | tail -5
RC_SY=${PIPESTATUS[0]}
echo "sync exit: $RC_SY"

echo
echo "=== 3. the transaction, printed for the record ==="
pacman -Su --print-format '%v %n' 2>/dev/null | sort > "$BK/plan.txt"
echo "packages in transaction: $(wc -l < "$BK/plan.txt")"
echo "--- headline entries ---"
grep -E ' (glibc|systemd|pacman|sudo|openssl|bash|coreutils|util-linux|flashrom|xorg-server|mesa)$' "$BK/plan.txt" || echo "(none)"

echo
echo "=== 4. UPGRADE ==="
START=$(date +%s)
pacman -Su --noconfirm --needed
RC=$?
END=$(date +%s)
echo
echo "### pacman exit code: $RC   elapsed: $((END-START)) s"

echo
echo "=== 5. verification, from inside this session ==="
echo "--- dependency graph ---"
pacman -Dk 2>&1 | latest=$(cat) ; echo "${latest:-no output}"

echo
echo "--- flashrom ---"
command -v flashrom
flashrom --version 2>&1 | head -3

echo
echo "--- the tools that had to survive ---"
for b in pacman sudo systemctl ssh bash; do
  printf '%-12s ' "$b"
  command -v "$b" >/dev/null 2>&1 && "$b" --version 2>&1 | head -1 || echo MISSING
done

echo
echo "--- sonames now ---"
ls -la /usr/lib/libcrypto.so* /usr/lib/libssl.so* 2>/dev/null

echo
echo "--- filesystem ---"
df -h /

echo
echo "############################################################"
echo "# DONE. exit=$RC"
echo "############################################################"
