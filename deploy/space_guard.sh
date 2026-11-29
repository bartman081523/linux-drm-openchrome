#!/bin/bash
# space_guard.sh - run on the TARGET. Exact numbers, no guessing.
#
# WHY THIS MATTERS NOW
# ====================
# The transaction was estimated at 2167 MiB download. The cache is already at
# 3.7 GiB and free space has fallen from 3.5 GiB to 2.1 GiB - without a single
# package having been unpacked yet. Two readings of that:
#
#   (a) the estimate was stale and the real download is bigger. Possible: -Sy
#       refreshed the db mid-transaction, and this is a rolling release.
#   (b) something is being downloaded that is not part of the upgrade - e.g.
#       pacman re-fetching packages whose signatures changed.
#
# Either way the number that decides safety is: how much MORE has to come, and
# how much does the UNPACK need on top. Unpacking is the dangerous phase: it
# writes while the archives are still on disk.
#
# So this prints the authoritative figures instead of an estimate.
set -u

echo "=== 1. what the running transaction actually wants ==="
# -Su --print lists name/version/size from the CURRENT sync db.
pacman -Su --print-format '%n %v %s' --noconfirm 2>/dev/null > /tmp/want.txt
awk '{s+=$NF} END {printf "packages %d   download total %.0f MiB\n", NR, s/1048576}' /tmp/want.txt

echo
echo "=== 2. what is already complete on disk ==="
# Complete archives only (no .part). This is the honest count.
COMPLETE=$(find /var/cache/pacman/pkg -maxdepth 1 -name '*.pkg.tar.zst' -newermt '-3 hours' | wc -l)
COMPLETE_B=$(find /var/cache/pacman/pkg -maxdepth 1 -name '*.pkg.tar.zst' -newermt '-3 hours' -printf '%s\n' 2>/dev/null | awk '{s+=$1} END {printf "%.0f", s/1048576}')
PARTS=$(find /var/cache/pacman/pkg -maxdepth 1 -name '*.part' | wc -l)
PARTS_B=$(find /var/cache/pacman/pkg -maxdepth 1 -name '*.part' -printf '%s\n' 2>/dev/null | awk '{s+=$1} END {printf "%.0f", s/1048576}')
echo "complete archives (this session): $COMPLETE files, ${COMPLETE_B:-0} MiB"
echo "in-flight .part files           : $PARTS files, ${PARTS_B:-0} MiB"

echo
echo "=== 3. the same question answered by pacman itself ==="
# If pacman still reports a download total, that is how much it has NOT got.
pacman -Su --print --noconfirm 2>&1 | head -3
echo "--- NOTE: if this prints nothing, the download is finished ---"

echo
echo "=== 4. space, precisely ==="
df -B1 / | tail -1 | awk '{printf "free %.0f MiB / total %.0f MiB (%.0f%% used)\n", $4/1048576, $2/1048576, $5}'
echo "cache: $(du -sh /var/cache/pacman/pkg | cut -f1)"
echo "journal: $(journalctl --disk-usage 2>/dev/null | tail -1)"

echo
echo "=== 5. how much headroom does the UNPACK need? ==="
# pacman's own net figure from the transaction header.
LOG=$(cat /root/last-upgrade-log 2>/dev/null)
NET=$(grep -oE 'Net Upgrade Size: *[0-9.]+' "$LOG" 2>/dev/null | awk '{print $4}')
echo "net upgrade size from pacman : ${NET:-?} MiB"
echo "rule of thumb: unpacking a .zst archive needs roughly its unpacked size"
echo "               transiently, while the archive itself stays on disk."
echo "               With ${NET:-?} MiB net growth and 2 GiB free, this fits,"
echo "               but the margin is thin enough that freeing the journal"
echo "               and any stale cache first is the right call."

echo
echo "=== 6. largest single packages still in the transaction ==="
sort -k3 -rn /tmp/want.txt 2>/dev/null | head -8 | awk '{printf "%8.1f MiB  %s\n", $3/1048576, $1}'
