#!/bin/sh
# run.sh - starts the Mandelbulber renderer on the local X display.
#
# WHAT THIS MACHINE ACTUALLY COSTS (measured on e5010, T7500, both cores free)
# ============================================================================
#   384x240   3.1 fps        (24-frame paired runs)
#   512x320   1.3 fps
#   640x400   0.9 fps
#   768x480   0.5 fps
#   900x560   0.4 fps
#   1280x800  0.17 fps
#
# Two threads are a clean 2x over one. A THIRD THREAD IS NOT FASTER, whatever a
# 6-frame sample may suggest: the first measurement showed +23% for 3 threads
# and it did not reproduce (2 threads 3.14/3.07 fps, 3 threads 3.13/2.61 fps over
# 16-frame runs, twice each). The +23% was sampling noise. Two is the answer on
# two cores; --threads is still there for experiments.
#
# WHAT DOES NOT HELP, ALSO MEASURED
# =================================
#   march steps   32 / 64 / 128 -> 1.41 / 1.37 / 1.37 fps at 512x320. Rays
#                 terminate early, so the step cap is not the cost. Raising it
#                 costs nothing; lowering it saves nothing.
#   iterations    5 vs 10 (paired, 24-frame runs, alternating): 2.973 vs 2.960
#                 fps, i.e. -0.4%. And the images are BIT IDENTICAL - 0 of
#                 163840 pixels differ. The escape test `r2 > 144` fires long
#                 before the cap. The knob is inert, not a trade-off; do not
#                 spend quality budget thinking about it.
#   governor      schedutil vs performance: 2.85 vs 2.96 fps average, inside
#                 the +-5% run-to-run spread. The "unstable" timings that
#                 suggested otherwise were 1196 MHz idle readings taken between
#                 runs. Frequency scaling is not the problem; the CPU is.
#   upscaling     present() costs 41-49 ms of a 300-500 ms frame (10%). The
#                 window is 504k pixels and is already cheap because the tonemap
#                 runs through a 4096-entry LUT instead of a pow() per channel.
#                 There is nothing to win there.
#
# WHAT DID HELP
# =============
#   -funsafe-math-optimizations: +5% live, +7.5% on a still, for 0.08% of
#   pixels differing by a mean of 0.0026/255. Safe here because neither
#   mb_soft.cpp nor math3d.hpp contains an isnan/isfinite test. The synth output
#   is bit identical to four decimals. In the Makefile, documented.
#
# The window size is the WINDOW size; the renderer scales its internal
# resolution adaptively to hold a ~420 ms frame budget. SPACE switches to
# progressive full-resolution HQ, which is where the quality actually comes
# from - the live pass is deliberately cheap (5 DE iterations, no shadows, no
# AO, no reflection march).
#
# Audio: the Aztec synth runs in its own thread and drives the tonemap. [m]
# mutes the output but keeps the clock, so the picture stays on the beat.

cd "$(dirname "$0")" || exit 1

THREADS=${MB_THREADS:-2}
W=${MB_W:-900}
H=${MB_H:-560}
EXP=${MB_EXP:-1}

exec ./mb_soft --exp "$EXP" --width "$W" --height "$H" --threads "$THREADS" "$@"
