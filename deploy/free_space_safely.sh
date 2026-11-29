#!/bin/bash
# free_space_safely.sh - run on the TARGET while pacman is downloading.
#
# THE CONSTRAINT
# ==============
# pacman is mid-download into /var/cache/pacman/pkg. Deleting anything in there
# that the running transaction still needs would corrupt the download and force a
# re-fetch at best, or leave a truncated archive that pacman installs at worst.
#
# So this ONLY touches things that cannot be part of the running transaction:
#   - /tmp files older than the upgrade start
#   - user caches (not used by pacman)
#   - old journal entries
#   - pacman cache entries whose package is NOT in the current transaction
#
# The last one is the risky-looking one and is implemented conservatively: build
# the exact set of filenames the transaction wants, then remove only files whose
# name is not in that set. No pattern matching on versions, because "looks like a
# different version" is how you delete the package being installed.
set -u

START_TS=$(stat -c %Y /root/last-upgrade-log 2>/dev/null || date +%s)
echo "upgrade started at: $(date -d "@$START_TS" -Is)"
echo "free before: $(df -B1 / | tail -1 | awk '{printf "%.0f MiB", $4/1048576}')"

echo
echo "=== 1. build the exact set of archives the transaction needs ==="
# --print gives URLs; take the basename of each.
pacman -Su --print --noconfirm 2>/dev/null | sed 's#.*/##' | sort -u > /tmp/wanted.txt
echo "files wanted by the transaction: $(wc -l < /tmp/wanted.txt)"

echo
echo "=== 2. remove cache entries NOT in that set ==="
REMOVED=0
FREED=0
while IFS= read -r f; do
  base=$(basename "$f")
  # keep anything the transaction names, and keep .part files (in flight)
  if grep -qxF "$base" /tmp/wanted.txt; then continue; fi
  case "$base" in *.part) continue ;; esac
  sz=$(stat -c %s "$f" 2>/dev/null || echo 0)
  if rm -f "$f" 2>/dev/null; then
    REMOVED=$((REMOVED+1)); FREED=$((FREED+sz))
  fi
done < <(find /var/cache/pacman/pkg -maxdepth 1 -name '*.pkg.tar.zst' 2>/dev/null)
echo "removed $REMOVED stale archives, freed $((FREED/1048576)) MiB"

echo
echo "=== 3. /tmp files older than the upgrade ==="
FREED2=$(find /tmp -maxdepth 1 -type f ! -name '*.part' -newermt "@$START_TS" -prune -o \
         -maxdepth 1 -type f -print 2>/dev/null | head -200 | \
         xargs -r stat -c %s 2>/dev/null | awk '{s+=$1} END {print s+0}')
# Only report; do not delete here. /tmp holds the probe scripts this session uses.
echo "older files in /tmp: $((FREED2/1048576)) MiB  (left alone - they are session tooling)"

echo
echo "=== 4. journal ==="
journalctl --disk-usage 2>/dev/null | tail -1

echo
echo "=== 5. result ==="
echo "free after : $(df -B1 / | tail -1 | awk '{printf "%.0f MiB", $4/1048576}')"
echo "cache now  : $(du -sh /var/cache/pacman/pkg | cut -f1)"
echo "--- parts still in flight (must survive) ---"
ls -la /var/cache/pacman/pkg/*.part 2>/dev/null | awk '{printf "  %.1f MiB %s\n", $5/1048576, $9}'
echo
echo "--- is pacman still alive and still downloading? ---"
pgrep -a pacman | head -2 || echo "pacman is not running!"
a=$(awk '/enp0s18/{print $2}' /proc/net/dev); sleep 5
b=$(awk '/enp0s18/{print $2}' /proc/net/dev)
echo "network rate: $(( (b-a)/5/1024 )) KiB/s"
