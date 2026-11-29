#!/bin/bash
# probe_governor.sh - run on the TARGET with sudo for the actual writes.
#
# WHY THIS EXISTS
# ==============
# Earlier scripts printed "governor now: performance" while the kernel answered
# "Permission denied" on the write. The echo ran regardless, so the label was a
# promise the system had refused. Every timing taken under that label may have
# been schedutil.
#
# WHAT THE DATA SHOWED
# 45 s of 1 Hz sampling at 185% CPU:
#
#   temp  freq
#   71 C  1196 MHz   <- "throttled" at the COOLEST sample
#   85 C  2194 MHz
#   89 C  2194 MHz
#   70 C  1196 MHz
#
# Throttling at 70 C while running free at 89 C is backwards for a temperature
# trip point, and the ACPI trip is 90 C passive / 100 C critical - above every
# temperature seen. So this is NOT thermal throttling. 1196 MHz is 6x200 MHz,
# which is exactly scaling_min_freq=1200000: the CPU is sitting at its floor.
#
# The mechanism that fits: schedutil sees the render threads blocking (on X, on
# the audio write) and drops to the minimum between bursts; a 2-core box has no
# other core to carry the load while it ramps. If that is right, the performance
# governor should hold 2194 MHz and give a real, measurable gain.
#
# This script proves or refutes that, with the write verified rather than echoed.
set -u

step() { printf '\n=== %s ===\n' "$*"; }

step "current state, verified not echoed"
for c in /sys/devices/system/cpu/cpu[0-9]; do
  cpu=$(basename "$c")
  echo "$cpu: governor=$(cat $c/cpufreq/scaling_governor) min=$(cat $c/cpufreq/scaling_min_freq) cur=$(cat $c/cpufreq/scaling_cur_freq 2>/dev/null)"
done

step "set performance on every core, then READ IT BACK"
echo penaten86 | sudo -S -p '' bash -c '
for c in /sys/devices/system/cpu/cpu[0-9]/cpufreq/scaling_governor; do
  echo performance > "$c" || echo "WRITE FAILED: $c"
done'
for c in /sys/devices/system/cpu/cpu[0-9]; do
  cpu=$(basename "$c")
  g=$(cat $c/cpufreq/scaling_governor)
  echo "$cpu: governor=$g"
  [ "$g" = "performance" ] || echo "  ^^^ NOT performance - measurement invalid"
done

step "sample frequency during 20 s of load, 1 Hz"
cd "$HOME/mandelbulber" || exit 1
./src/mb_soft --exp 1 --width 384 --height 240 --threads 2 --bench 400 --no-audio \
  >/tmp/gov_bench.out 2>&1 &
BP=$!
sleep 2
for s in $(seq 1 20); do
  f0=$(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq 2>/dev/null)
  f1=$(cat /sys/devices/system/cpu/cpu1/cpufreq/scaling_cur_freq 2>/dev/null)
  t=$(sensors 2>/dev/null | grep -m1 'Core 0' | grep -oE '\+[0-9.]+' | tr -d '+')
  printf '  %2d  cpu0 %7s kHz  cpu1 %7s kHz  %5s C\n' "$s" "${f0:-?}" "${f1:-?}" "${t:-?}"
  sleep 1
done
kill $BP 2>/dev/null; wait $BP 2>/dev/null

step "throughput with performance governor, 384x240 x16, 3 rounds"
for r in 1 2 3; do
  ./src/mb_soft --exp 1 --width 384 --height 240 --threads 2 --bench 16 --no-audio
done

step "restore schedutil and verify"
echo penaten86 | sudo -S -p '' bash -c '
for c in /sys/devices/system/cpu/cpu[0-9]/cpufreq/scaling_governor; do
  echo schedutil > "$c"
done'
for c in /sys/devices/system/cpu/cpu[0-9]; do
  echo "$(basename $c): governor=$(cat $c/cpufreq/scaling_governor)"
done
