#!/bin/bash
# probe_home_usage.sh - read-only. /home is at 100% (161 MB free of 21 GB),
# which aborted the flashrom build and is a risk in its own right: a full home
# breaks session state, caches and any tool that writes a lock file.
set -u

echo "=== top-level sizes under /home (sorted, du -x stays on one filesystem) ==="
du -xh --max-depth=2 /home 2>/dev/null | sort -rh | head -25

echo
echo "=== the big single files everywhere on / (not just home) ==="
find /home /root /var /opt -xdev -type f -size +100M 2>/dev/null \
  -printf '%10s  %p\n' | sort -rn | head -20

echo
echo "=== home of the user ==="
du -xh --max-depth=1 /home/julian 2>/dev/null | sort -rh | head -20

echo
echo "=== deleted-but-open files: space held by running processes ==="
echo penaten86 | sudo -S -p '' lsof -nP 2>/dev/null | awk '$5=="REG" && /deleted/ {print $7, $9}' \
  | sort -rn | head -10 || echo "(lsof not installed)"

echo
echo "=== caches that are safe to consider ==="
for d in /home/julian/.cache /home/julian/.local/share/Trash /var/cache/pacman/pkg; do
  [ -d "$d" ] && printf '%-40s %s\n' "$d" "$(du -sh "$d" 2>/dev/null | cut -f1)"
done
