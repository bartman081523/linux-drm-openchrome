#!/bin/bash
# wait_for_upgrade.sh - run with sudo on the TARGET.
# Blocks until no pacman process is left, then prints the complete outcome.
# Prints progress every 60 s so a still-running upgrade is distinguishable from
# a hung one.
set -u

LOG=$(cat /root/last-upgrade2-log 2>/dev/null || echo "")
echo "logfile=$LOG"
echo "runout=/root/upgrade2-run.out"
START=$(date +%s)

while pgrep -x pacman >/dev/null 2>&1 || pgrep -f 'fix_conflict_and_upgrade' >/dev/null 2>&1; do
    E=$(( $(date +%s) - START ))
    PROG=$(grep -oE '\(([0-9]+)/([0-9]+)\)' "$LOG" 2>/dev/null | tail -1)
    LAST=$(tail -1 "$LOG" 2>/dev/null | cut -c1-90)
    FREE=$(df -B1 / | tail -1 | awk '{printf "%.0f", $4/1048576}')
    printf '[%4ds] prog=%-10s free=%sMiB  %s\n' "$E" "${PROG:-none}" "$FREE" "$LAST"
    sleep 60
done

END=$(date +%s)
echo
echo "############ finished after $((END-START)) s ############"
echo
echo "--- runout tail ---"
tail -40 /root/upgrade2-run.out 2>&1
echo
echo "--- pacman log: errors ---"
grep -iE '^error|conflict|exists in filesystem|could not|failed to commit' "$LOG" 2>/dev/null | head -20 || echo "(none)"
echo
echo "--- pacman log tail ---"
tail -15 "$LOG" 2>/dev/null
