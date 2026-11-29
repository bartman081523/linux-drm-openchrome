#!/bin/bash
# pinned_bench.sh - run on the TARGET, with the CPU governor pinned.
#
# WHY
# ===
# Three measurement problems kept making the numbers meaningless:
#
#   1. FREQUENCY. `schedutil` lets the T7500 drop to 1197 MHz mid-run (measured:
#      min 1197, mean 1734, max 2194 within one 16-frame benchmark). A 1.8x clock
#      swing across arms is larger than anything the code change does.
#   2. BACKGROUND LOAD. Two cores, and the ssh session, X, and session housekeeping
#      all take slices. Run-to-run swings of 2x were observed on one binary.
#   3. ORDER. A-then-B attributes a load drift to whichever arm happened to run
#      during it.
#
# So: pin `performance`, alternate A/B, and report the MINIMUM over rounds - the
# fastest round is the closest available estimate of what the code costs when it
# actually gets the CPU. The governor is restored before the script exits, also
# on failure.
set -u

GOV=/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor
ORIG=$(cat "$GOV")
restore() {
  echo penaten86 | sudo -S -p '' bash -c "for c in /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor; do echo $ORIG > \$c; done" 2>/dev/null
  echo "governor restored to $ORIG"
}
trap restore EXIT

echo penaten86 | sudo -S -p '' bash -c 'for c in /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor; do echo performance > $c; done' 2>/dev/null
echo "governor now: $(cat $GOV)"
echo "top cpu before: $(ps -eo comm,pcpu --sort=-pcpu | sed -n 2p)"

cd "$HOME/mandelbulber" || exit 1
N6=/tmp/mb_n6
N4=/tmp/mb_n4
[ -x "$N6" ] && [ -x "$N4" ] || { echo "missing binaries"; exit 1; }

run() {  # bin w h frames
  "$1" --exp 1 --width "$2" --height "$3" --threads 2 --bench "$4" --no-audio \
    | sed 's/.*fps=\([0-9.]*\).*/\1/'
}

echo
echo "=== 384x240, 16 frames, 4 alternating rounds, governor=performance ==="
A6=""; A4=""
for r in 1 2 3 4; do
  x6=$(run "$N6" 384 240 16); x4=$(run "$N4" 384 240 16)
  A6="$A6 $x6"; A4="$A4 $x4"
  printf '  round %d   n6 %6s   n4 %6s\n' "$r" "$x6" "$x4"
done

echo
echo "=== 900x560, 2 frames, 3 rounds ==="
B6=""; B4=""
for r in 1 2 3; do
  y6=$(run "$N6" 900 560 2); y4=$(run "$N4" 900 560 2)
  B6="$B6 $y6"; B4="$B4 $y4"
  printf '  round %d   n6 %6s   n4 %6s\n' "$r" "$y6" "$y4"
done

echo
python3 - "$A6" "$A4" "$B6" "$B4" <<'PY'
import sys
def parse(s): return [float(x) for x in s.split()]
def rep(name, s6, s4):
    m6, m4 = min(parse(s6)), min(parse(s4))
    print(f"{name}:  n6 best {m6:.2f}  n4 best {m4:.2f}   ->  {m4/m6:.3f}x")
A6,A4,B6,B4 = sys.argv[1:5]
rep("384x240", A6, A4)
rep("900x560", B6, B4)
PY

echo
echo "=== image delta ==="
"$N6" --exp 1 --width 512 --height 320 --threads 2 --bench 4 --bench-still /tmp/g_n6.ppm --no-audio >/dev/null
"$N4" --exp 1 --width 512 --height 320 --threads 2 --bench 4 --bench-still /tmp/g_n4.ppm --no-audio >/dev/null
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
w,h,a=rd('/tmp/g_n6.ppm'); _,_,b=rd('/tmp/g_n4.ppm')
n=w*h; nd=0; mx=0; tot=0
for k in range(n):
    o=k*3
    d=max(abs(a[o]-b[o]),abs(a[o+1]-b[o+1]),abs(a[o+2]-b[o+2]))
    if d: nd+=1
    mx=max(mx,d); tot+=d
print(f"pixels {n}  differ {nd} ({100*nd/n:.4f}%)  max {mx}/255  mean {tot/n:.6f}")
if nd==0: print("RESULT images-identical")
elif mx<=1: print(f"RESULT images-off-by-one-on-{nd}-pixels (tonemap boundary)")
else: print(f"RESULT images-materially-different max={mx}")
PY
