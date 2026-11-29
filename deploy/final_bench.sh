#!/bin/bash
# final_bench.sh - run on the TARGET.
#
# WHY MIN-OF-N AND NOT THE MEAN
# =============================
# This machine shows 2-4x run-to-run swings at 900x560 because background work
# (session setup, log rotation, the ssh session itself) steals cores from a
# 2-core box. A mean over such runs measures the background load, not the code.
# The minimum over alternating rounds is the closest available estimate of what
# the renderer can do when it actually gets the cores: the slow rounds are them
# competing, the fastest round is the machine.
#
# Alternating A/B, not A-then-B: a drift in background load would otherwise be
# attributed to whichever arm ran second.
set -u
cd "$HOME/mandelbulber" || exit 1

N6=/tmp/mb_n6      # 6 DE evaluations per normal (previous)
N4=/tmp/mb_n4      # 4 DE evaluations, same arithmetic (current)

rounds=4
declare -a a6 a4 b6 b4

echo "load before: $(cut -d' ' -f1-3 /proc/loadavg)"
echo

echo "=== 384x240, 16 frames ==="
for r in $(seq $rounds); do
  o6=$("$N6" --exp 1 --width 384 --height 240 --threads 2 --bench 16 --no-audio | sed 's/.*fps=\([0-9.]*\).*/\1/')
  o4=$("$N4" --exp 1 --width 384 --height 240 --threads 2 --bench 16 --no-audio | sed 's/.*fps=\([0-9.]*\).*/\1/')
  a6+=("$o6"); a4+=("$o4")
  printf '  round %d   n6 %6s   n4 %6s\n' "$r" "$o6" "$o4"
done

echo
echo "=== 900x560, 3 frames ==="
for r in $(seq $rounds); do
  o6=$("$N6" --exp 1 --width 900 --height 560 --threads 2 --bench 3 --no-audio | sed 's/.*fps=\([0-9.]*\).*/\1/')
  o4=$("$N4" --exp 1 --width 900 --height 560 --threads 2 --bench 3 --no-audio | sed 's/.*fps=\([0-9.]*\).*/\1/')
  b6+=("$o6"); b4+=("$o4")
  printf '  round %d   n6 %6s   n4 %6s\n' "$r" "$o6" "$o4"
done

echo
echo "load after:  $(cut -d' ' -f1-3 /proc/loadavg)"

python3 - "${a6[*]}" "${a4[*]}" "${b6[*]}" "${b4[*]}" <<'PY'
import sys
a6,a4,b6,b4 = ([float(x) for x in s.split()] for s in sys.argv[1:5])
def rep(name, x6, x4):
    m6, m4 = min(x6), min(x4)
    print(f"{name}")
    print(f"  n6  {x6}  best {m6:.2f}")
    print(f"  n4  {x4}  best {m4:.2f}")
    print(f"  best-of-n speedup: {m4/m6:.3f}x")
rep("384x240", a6, a4)
print()
rep("900x560", b6, b4)
PY

echo
echo "=== image delta (same frame, both binaries) ==="
"$N6" --exp 1 --width 512 --height 320 --threads 2 --bench 4 --bench-still /tmp/f_n6.ppm --no-audio >/dev/null
"$N4" --exp 1 --width 512 --height 320 --threads 2 --bench 4 --bench-still /tmp/f_n4.ppm --no-audio >/dev/null
python3 - <<'PY'
def rd(p):
    d=open(p,'rb').read(); parts=[];i=0
    while len(parts)<4:
        while d[i:i+1].isspace(): i+=1
        j=i
        while not d[j:j+1].isspace(): j+=1
        parts.append(d[i:j]); i=j
    i+=1
    w,h=int(parts[1]),int(parts[2])
    return w,h,d[i:i+w*h*3]
w,h,a=rd('/tmp/f_n6.ppm'); _,_,b=rd('/tmp/f_n4.ppm')
n=w*h; nd=0; mx=0; tot=0
for k in range(n):
    o=k*3
    d=max(abs(a[o]-b[o]),abs(a[o+1]-b[o+1]),abs(a[o+2]-b[o+2]))
    if d: nd+=1
    mx=max(mx,d); tot+=d
print(f"pixels {n}  differing {nd} ({100*nd/n:.4f}%)  max delta {mx}/255  mean {tot/n:.6f}")
print("RESULT images-identical" if nd==0 else
      f"RESULT images-differ-by-{mx}-on-{nd}-pixels")
PY
