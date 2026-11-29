#!/bin/bash
# probe_total_gain.sh - run on the TARGET.
#
# The honest headline number: how much faster is the renderer now than the
# version that was running before this session's work?
#
# The baseline is commit 1ac0a31 - the last state before the SIMD march and the
# four-sample normal existed. It is built here from the source at that commit,
# so the comparison is between two binaries built on the same machine with the
# same flags, not between numbers recorded at different times under different
# thermal conditions.
#
# WHY BEST-OF-N AND NOT THE MEAN
# This box spends ~50% of its time at 1197 MHz because of a 91 C / 71 C thermostat
# below the kernel (see docs/MANDELBULBER-E5010.md). A mean over such a machine
# measures the thermostat phase, not the code. Minimum frame time over several
# alternating rounds is the closest available estimate of capability.
#
# Alternating arms within a round, so a slow phase cannot be blamed on whichever
# binary happened to run second.
set -u
cd "$HOME/mandelbulber" || exit 1

OLD=/tmp/mb_baseline
CUR=/tmp/mb_current

echo "=== sources present? ==="
ls -la /tmp/mb_baseline.cpp /tmp/mb_current.cpp 2>&1 | awk '{print $5, $9}'

g++ -std=c++20 -O3 -march=native -fno-math-errno -ffp-contract=fast \
    -funsafe-math-optimizations /tmp/mb_baseline.cpp -o "$OLD" \
    -lX11 -lXext -lpulse-simple -lpulse -lpthread 2>&1 | grep -E ' error' | head
g++ -std=c++20 -O3 -march=native -fno-math-errno -ffp-contract=fast \
    -funsafe-math-optimizations /tmp/mb_current.cpp -o "$CUR" \
    -lX11 -lXext -lpulse-simple -lpulse -lpthread 2>&1 | grep -E ' error' | head

for b in "$OLD" "$CUR"; do
  [ -x "$b" ] || { echo "missing $b"; exit 1; }
done

echo
echo "=== baseline identifies itself as SIMD-free? ==="
"$OLD" --help 2>&1 | grep -c 'no-simd' || true

echo
echo "=== A/B, 384x240, 16 frames, 4 alternating rounds ==="
declare -a oldv curw
for r in 1 2 3 4; do
  o=$("$OLD" --exp 1 --width 384 --height 240 --threads 2 --bench 16 --no-audio \
        | sed 's/.*fps=\([0-9.]*\).*/\1/')
  c=$("$CUR" --exp 1 --width 384 --height 240 --threads 2 --bench 16 --no-audio \
        | sed 's/.*fps=\([0-9.]*\).*/\1/')
  oldv+=("$o"); curw+=("$c")
  printf '  round %d   baseline %6s   current %6s\n' "$r" "$o" "$c"
done

echo
echo "=== A/B, 900x560, 2 frames, 3 alternating rounds ==="
declare -a oldw curx
for r in 1 2 3; do
  o=$("$OLD" --exp 1 --width 900 --height 560 --threads 2 --bench 2 --no-audio \
        | sed 's/.*fps=\([0-9.]*\).*/\1/')
  c=$("$CUR" --exp 1 --width 900 --height 560 --threads 2 --bench 2 --no-audio \
        | sed 's/.*fps=\([0-9.]*\).*/\1/')
  oldw+=("$o"); curx+=("$c")
  printf '  round %d   baseline %6s   current %6s\n' "$r" "$o" "$c"
done

python3 - "${oldv[*]}" "${curw[*]}" "${oldw[*]}" "${curx[*]}" <<'PY'
import sys
o4,c4,o9,c9 = ([float(x) for x in s.split()] for s in sys.argv[1:5])
for label, a, b in (("384x240", o4, c4), ("900x560", o9, c9)):
    ma, mb = min(a), min(b)
    print(f"\n{label}")
    print(f"  baseline (pre-SIMD)  {ma:.2f} fps   all: {a}")
    print(f"  current              {mb:.2f} fps   all: {b}")
    print(f"  TOTAL GAIN           {mb/ma:.2f}x")
PY
