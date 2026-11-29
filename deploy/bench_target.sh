#!/bin/bash
# bench_target.sh - runs on e5010. Alternating A/B on an otherwise idle machine.
set -u
cd "$HOME/mandelbulber" || exit 1

echo "=== load before ==="
cat /proc/loadavg

echo
echo "--- new binary: vectorised normal, 384x240, 16 frames ---"
for r in 1 2 3; do
  ./src/mb_soft --exp 1 --width 384 --height 240 --threads 2 --bench 16 --no-audio
done

echo
echo "--- new binary: 900x560, 3 frames ---"
for r in 1 2; do
  ./src/mb_soft --exp 1 --width 900 --height 560 --threads 2 --bench 3 --no-audio
done

if [ -x /tmp/mb_n6 ]; then
  echo
  echo "--- old binary: six scalar normal samples, 384x240 ---"
  for r in 1 2 3; do
    /tmp/mb_n6 --exp 1 --width 384 --height 240 --threads 2 --bench 16 --no-audio
  done
  echo
  echo "--- old binary: 900x560, 3 frames ---"
  for r in 1 2; do
    /tmp/mb_n6 --exp 1 --width 900 --height 560 --threads 2 --bench 3 --no-audio
  done
else
  echo "(/tmp/mb_n6 missing - rebuilt with --no-simd as the comparison baseline)"
  echo "--- scalar path of the NEW binary (--no-simd), 384x240 ---"
  for r in 1 2 3; do
    ./src/mb_soft --exp 1 --width 384 --height 240 --threads 2 --bench 16 --no-audio --no-simd
  done
fi

echo
echo "=== load after ==="
cat /proc/loadavg
