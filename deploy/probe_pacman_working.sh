#!/bin/bash
# probe_pacman_working.sh - run with sudo on the TARGET.
#
# WHY
# ===
# pacman has been sitting at "checking package integrity..." for minutes. Two
# explanations fit and they call for opposite actions:
#
#   (a) it is verifying 769 archives, each a zstd stream that has to be
#       decompressed to hash its contents. On a 2-core 2.2 GHz CPU with a slow
#       disk, that is genuinely minutes - not a hang.
#   (b) it is stuck: waiting on a lock, a network key fetch, or a prompt that
#       --noconfirm did not satisfy.
#
# A single reading cannot tell them apart. What can: the process's own I/O and CPU
# counters sampled twice. If read_bytes and the CPU time both grow, it is working.
# If they are flat while the state is R, it is spinning. If the state is S, it is
# waiting for something.
#
# /proc/<pid>/io is root-only, which is why this needs sudo - the earlier attempt
# from a user shell printed nothing and looked like a stall when it was only an
# unreadable file.
set -u

PID=$(pgrep -x pacman | head -1)
if [ -z "$PID" ]; then
  echo "RESULT pacman-not-running"
  exit 0
fi
echo "pacman pid: $PID"

echo
echo "=== state and accounting, sample 1 ==="
ps -o pid,stat,pcpu,etime,time,args -p "$PID"
grep -E '^(read_bytes|write_bytes|rchar|wchar)' "/proc/$PID/io" 2>/dev/null || echo "io unreadable"

T1=$(awk '{print $14+$15}' "/proc/$PID/stat" 2>/dev/null)
R1=$(awk '/read_bytes/{print $2}' "/proc/$PID/io" 2>/dev/null)
W1=$(awk '/write_bytes/{print $2}' "/proc/$PID/io" 2>/dev/null)
S1=$(stat -c %s "$(cat /root/last-upgrade-log)" 2>/dev/null || echo 0)

echo
echo "=== waiting 20 s ==="
sleep 20

echo
echo "=== sample 2 ==="
ps -o pid,stat,pcpu,etime,time,args -p "$PID"
grep -E '^(read_bytes|write_bytes|rchar|wchar)' "/proc/$PID/io" 2>/dev/null || echo "io unreadable"

T2=$(awk '{print $14+$15}' "/proc/$PID/stat" 2>/dev/null)
R2=$(awk '/read_bytes/{print $2}' "/proc/$PID/io" 2>/dev/null)
W2=$(awk '/write_bytes/{print $2}' "/proc/$PID/io" 2>/dev/null)
S2=$(stat -c %s "$(cat /root/last-upgrade-log)" 2>/dev/null || echo 0)

echo
echo "=== deltas over 20 s ==="
echo "cpu ticks    : ${T1:-?} -> ${T2:-?}   delta $(( ${T2:-0} - ${T1:-0} ))  (100 ticks = 1 s of CPU)"
echo "read_bytes   : ${R1:-?} -> ${R2:-?}   delta $(( (${R2:-0} - ${R1:-0}) / 1024 )) KiB"
echo "write_bytes  : ${W1:-?} -> ${W2:-?}   delta $(( (${W2:-0} - ${W1:-0}) / 1024 )) KiB"
echo "log size     : ${S1} -> ${S2}   delta $(( S2 - S1 )) bytes"

echo
echo "=== what is it waiting on, if anything ==="
echo "--- wchan ---"
cat "/proc/$PID/wchan" 2>/dev/null; echo
echo "--- open file descriptors ---"
ls -l "/proc/$PID/fd" 2>/dev/null | tail -8

echo
echo "=== verdict ==="
CPU_D=$(( ${T2:-0} - ${T1:-0} ))
RD_D=$(( (${R2:-0} - ${R1:-0}) / 1024 ))
ST=$(ps -o stat= -p "$PID" 2>/dev/null | tr -d ' ')
if [ "$CPU_D" -gt 50 ] && [ "$RD_D" -gt 1024 ]; then
  echo "RESULT working: ${CPU_D} ticks cpu and ${RD_D} KiB read in 20 s (hashing archives)"
elif [ "${ST#*S}" != "$ST" ] || [ "${ST#*D}" != "$ST" ]; then
  echo "RESULT waiting: state '$ST' - check for a lock or a prompt"
else
  echo "RESULT unclear: cpu ${CPU_D} ticks, read ${RD_D} KiB, state $ST"
fi
