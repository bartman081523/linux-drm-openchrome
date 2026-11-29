#!/bin/bash
# bench_controlled.sh - A/B under a FIXED cpu frequency.
#
# WHY THIS IS NECESSARY, NOT PEDANTRY
# ===================================
# The previous runs on this machine produced numbers that moved by a factor of 4
# between repetitions of the SAME binary (1.73 to 9.29 fps). Sampling
# scaling_cur_freq during a run showed why: the clock sits at 1197 MHz, ramps to
# 2194, and wanders in between, because schedutil has no reason to stay pinned
# for a 4-second burst. Every A/B in this session that showed "faster" or
# "slower" was partly measuring the power governor.
#
# So: pin the governor to `performance` for the duration, measure, restore the
# original governor afterwards even if the script dies (trap). The change touches
# /sys only; nothing is written to disk, and the original value is restored.
#
# Both variants come from ONE binary via --normal6, so build flags, inlining and
# register allocation are identical. That is what makes the comparison mean
# something: the only difference is four estimator calls instead of six.
set -u
cd "$HOME/mandelbulber" || exit 1

GOV_FILES=(/sys/devices/system/cpu/cpu*/cpufreq/scaling_governor)
ORIG=$(cat "${GOV_FILES[0]}" 2>/dev/null)

restore() {
  for f in "${GOV_FILES[@]}"; do
    echo "$ORIG" > "$f" 2>/dev/null || true
  done
  rm -f /tmp/freq_sampling
  echo "--- governor restored to $ORIG ---"
}
trap restore EXIT INT TERM

echo "original governor: $ORIG"
for f in "${GOV_FILES[@]}"; do echo performance > "$f" 2>/dev/null || true; done
echo "now: $(cat "${GOV_FILES[0]}")"
echo

BIN=./src/mb_soft
[ -x "$BIN" ] || BIN=./mb_soft
echo "binary: $BIN"
echo "--- does it know the diagnostic flag? ---"
"$BIN" --help 2>&1 | grep -c normal6 || true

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
  out=$("$@" 2>&1 | tail -1)
  rm -f /tmp/freq_sampling
  wait "$spid" 2>/dev/null
  local mhz
  mhz=$(awk '{for(i=1;i<=NF;i++){s+=$i; if(n==0||$i<mn)mn=$i; if($i>mx)mx=$i; n++}}
             END{if(n>0) printf "%.0f/%.0f/%.0f", mn/1000, s/n/1000, mx/1000; else printf "n/a"}' "$freq_log")
  printf '%-28s | %-72s | MHz %s\n' "$label" "$out" "$mhz"
  : > "$freq_log"
}

echo
echo "=== 4-call normal (current) vs 6-call normal (--normal6), 384x240, 16 frames ==="
for r in 1 2 3 4; do
  run_case "normal4 #$r" "$BIN" --exp 1 --width 384 --height 240 --threads 2 --bench 16 --no-audio
  run_case "normal6 #$r" "$BIN" --exp 1 --width 384 --height 240 --threads 2 --bench 16 --no-audio --normal6
done

echo
echo "=== image identity: both forms, same binary, same frame ==="
"$BIN" --exp 1 --width 512 --height 320 --threads 2 --bench 4 --bench-still /tmp/c_n4.ppm --no-audio >/dev/null 2>&1
"$BIN" --exp 1 --width 512 --height 320 --threads 2 --bench 4 --bench-still /tmp/c_n6.ppm --no-audio --normal6 >/dev/null 2>&1
if cmp -s /tmp/c_n4.ppm /tmp/c_n6.ppm; then
  echo "RESULT images-identical (4 calls and 6 calls produce the same bytes)"
else
  echo "RESULT images-differ"
  cmp -l /tmp/c_n4.ppm /tmp/c_n6.ppm 2>/dev/null | wc -l
fi
