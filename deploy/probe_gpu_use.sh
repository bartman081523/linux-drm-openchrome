#!/bin/bash
# probe_gpu_use.sh - does the GPU actually do anything in the current pipeline,
# and can it do more?
#
# The CPU is saturated, so any work the GPU takes over is real headroom. The repo
# already established what the 2D block can do (docs/2D-CAPABILITIES.md: fill,
# copy, 8x8 pattern, inclusive clipping, lines - but explicitly NO scaling and no
# alpha, both measured negatives). So the question is not "can the GPU do
# something impressive" but "is it already doing the copy, and is there anything
# in the present path it could take over".
set -u

echo "=== is Xorg using the 2D engine (EXA) or software fallback? ==="
echo penaten86 | sudo -S -p '' grep -iE 'EXA|accel|DRI|shadowfb|NoAccel' /var/log/Xorg.0.log 2>/dev/null \
  | head -20

echo
echo "=== which acceleration module is loaded ==="
grep -iE '\(II\) (Loading|Using).*(exa|via|openchrome)' /var/log/Xorg.0.log 2>/dev/null | head -10

echo
echo "=== how much CPU does X actually burn during rendering? ==="
ps -eo comm,%cpu,etime --sort=-%cpu | head -6
echo
echo "(mb_soft holds the cores; Xorg only touches the finished image)"

echo
echo "=== the present path in mb_soft: what it does per frame ==="
echo "bilinear upscale tgt(598x372) -> window(900x560) on the CPU, then XShmPutImage"
echo "measured: present 41-49 ms of a 300-500 ms frame (10%)"

echo
echo "=== can the 2D engine do a scaled blit? repo answer, already measured ==="
grep -A6 'scaling does not exist' /run/media/julian/ML6/openchrome/docs/2D-CAPABILITIES.md 2>/dev/null \
  || echo "(doc not reachable from the target)"

echo
echo "=== VRAM and aperture as the kernel sees it ==="
echo penaten86 | sudo -S -p '' dmesg 2>/dev/null | grep -iE 'via|drm' | grep -iE 'vram|memory|aperture|256|128' | head -8
