#!/bin/bash
# bench_ab.sh - A/B benchmark, run on the TARGET.
#
# Written as a file on purpose: passing multi-step bash through ssh -c kept
# breaking on unquoted parentheses in echo lines, and those failures looked like
# benchmark results in the log. A script cannot be mangled by the outer shell.
set -u

cd "$HOME/mandelbulber" || exit 1

BIN_N6=/tmp/mb_n6     # 6 distance-estimator calls per normal
BIN_N4=/tmp/mb_n4     # 4 calls, same arithmetic

for b in "$BIN_N6" "$BIN_N4"; do
  [ -x "$b" ] || { echo "missing $b"; exit 1; }
done

echo "=== idle load before measuring ==="
cat /proc/loadavg
echo "--- top cpu consumers ---"
ps -eo comm,pcpu --sort=-pcpu | head -5

echo
echo "=== 384x240, 16 frames, 3 alternating rounds ==="
for r in 1 2 3; do
  printf 'n6  '
  "$BIN_N6" --exp 1 --width 384 --height 240 --threads 2 --bench 16 --no-audio
  printf 'n4  '
  "$BIN_N4" --exp 1 --width 384 --height 240 --threads 2 --bench 16 --no-audio
done

echo
echo "=== 900x560, 3 frames, 2 rounds ==="
for r in 1 2; do
  printf 'n6  '
  "$BIN_N6" --exp 1 --width 900 --height 560 --threads 2 --bench 3 --no-audio
  printf 'n4  '
  "$BIN_N4" --exp 1 --width 900 --height 560 --threads 2 --bench 3 --no-audio
done

echo
echo "=== image identity: same frame from both binaries ==="
"$BIN_N6" --exp 1 --width 512 --height 320 --threads 2 --bench 4 \
  --bench-still /tmp/ab_n6.ppm --no-audio
"$BIN_N4" --exp 1 --width 512 --height 320 --threads 2 --bench 4 \
  --bench-still /tmp/ab_n4.ppm --no-audio
if cmp -s /tmp/ab_n6.ppm /tmp/ab_n4.ppm; then
  echo "RESULT images-identical"
else
  echo "RESULT images-differ"
fi
md5sum /tmp/ab_n6.ppm /tmp/ab_n4.ppm
