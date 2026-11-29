#!/bin/bash
# bench_pinned.sh - benchmark with the frequency and load recorded DURING each
# run, because run-to-run swings of 2x on this machine were not explained by
# anything I had measured.
#
# The hypothesis under test: the frame time tracks the CPU clock, not the code.
# schedutil on a T7500 with no AVX idles at 1200 MHz and ramps to 2200 MHz, and a
# 4-second benchmark can sit entirely in either state. If that is what is
# happening, then every A/B comparison in this session that showed "regression"
# was measuring the power governor.
#
# Method: sample scaling_cur_freq every 200 ms in the background while the
# benchmark runs, and report min/mean/max MHz next to the fps.
set -u
cd "$HOME/mandelbulber" || exit 1

freq_log=/tmp/freq_samples.txt
: > "$freq_log"

sampler() {
  while [ -f /tmp/freq_sampling ]; do
    for c in /sys/devices/system/cpu/cpu0/cpufreq /sys/devices/system/cpu/cpu1/cpufreq; do
      cat "$c/scaling_cur_freq" 2>/dev/null
    done | tr '\n' ' ' >> "$freq_log"
    echo >> "$freq_log"
    sleep 0.2
  done
}

run_case() {
  local label="$1"; shift
  touch /tmp/freq_sampling
  sampler &
  local spid=$!
  local out
  out=$("$@" 2>&1)
  rm -f /tmp/freq_sampling
  wait "$spid" 2>/dev/null

  local mhz
  mhz=$(awk '{for(i=1;i<=NF;i++){s+=$i; if(n==0||$i<mn)mn=$i; if($i>mx)mx=$i; n++}}
             END{if(n>0) printf "%.0f %.0f %.0f", mn/1000, s/n/1000, mx/1000; else printf "n/a"}' "$freq_log")
  printf '%-34s %s   MHz(min/mean/max)=%s\n' "$label" "$out" "$mhz"
  : > "$freq_log"
}

echo "=== governor: $(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor) ==="
echo "=== available: $(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_available_governors) ==="
echo

for r in 1 2 3; do
  run_case "n4 simd 384x240 #$r" ./src/mb_soft --exp 1 --width 384 --height 240 --threads 2 --bench 16 --no-audio
done

for r in 1 2 3; do
  run_case "n4 scalar 384x240 #$r" ./src/mb_soft --exp 1 --width 384 --height 240 --threads 2 --bench 16 --no-audio --no-simd
done

rm -f /tmp/freq_sampling
