#!/bin/bash
# probe_thermal.sh - run on the TARGET.
#
# THE QUESTION
# ============
# A sustained bench showed 5.71 fps in round 1 falling to 2.59 fps by round 4,
# with the same binary and governor=performance. Two explanations fit:
#
#   (a) thermal throttling - the package heats until the firmware lowers the
#       multiplier, and the drop is physical;
#   (b) something else stealing the cores partway through.
#
# I got this wrong twice already on this machine: first blaming schedutil for
# frame time when the 1196 MHz readings were idle samples taken BETWEEN runs,
# then reading a single load average as if it were instantaneous. So this probe
# samples temperature, per-core frequency and the actual CPU share of the render
# process DURING the load, once per second, and shows the trend.
#
# A single number cannot distinguish (a) from (b). The shape over time can:
# throttling is monotone down as temperature rises, stealing is spiky.
set -u
cd "$HOME/mandelbulber" || exit 1

BIN=./src/mb_soft
[ -x "$BIN" ] || { echo "missing $BIN"; exit 1; }

echo "=== governor ==="
cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor

echo
echo "=== idle baseline: temp and freq before any load ==="
for i in 1 2 3; do
  t=$(sensors 2>/dev/null | grep -m1 'Core 0' | grep -oE '\+[0-9.]+' | tr -d '+')
  f=$(grep -m1 'cpu MHz' /proc/cpuinfo | awk '{print $4}')
  printf '  idle %d: %5s C  %7s MHz\n' "$i" "${t:-?}" "${f:-?}"
  sleep 1
done

echo
echo "=== sustained load: 1 s samples, 384x240 for 45 s ==="
printf '  %-4s %8s %10s %10s\n' "t" "temp_C" "freq_MHz" "mb_%cpu"

"$BIN" --exp 1 --width 384 --height 240 --threads 2 --bench 400 --no-audio \
  > /tmp/thermal_bench.out 2>&1 &
BENCHPID=$!
sleep 1
RENDER=$(pgrep -x mb_soft | head -1)

for s in $(seq 1 45); do
  t=$(sensors 2>/dev/null | grep -m1 'Core 0' | grep -oE '\+[0-9.]+' | tr -d '+')
  f=$(grep -m1 'cpu MHz' /proc/cpuinfo | awk '{print $4}')
  c=$(ps -o pcpu= -p "${RENDER:-0}" 2>/dev/null | tr -d ' ')
  printf '  %-4s %8s %10s %10s\n' "$s" "${t:-?}" "${f:-?}" "${c:-0}"
  sleep 1
done

kill "$BENCHPID" 2>/dev/null
wait "$BENCHPID" 2>/dev/null

echo
echo "=== final ==="
sensors 2>/dev/null | grep -E 'Core [01]|temp1'
tail -1 /tmp/thermal_bench.out 2>/dev/null
