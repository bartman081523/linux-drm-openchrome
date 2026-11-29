#!/bin/sh
# run.sh — starts the Mandelbulber renderer on the local X display.
#
# WHY --threads DEFAULTS TO 2 NOW
# ==============================
# It used to default to 1, with a comment explaining that 1 was measured faster
# than 2 (2.01 vs 0.94 fps at 320x200) because an unrelated camera service held
# ~60% of one of the two cores. That was true, and it is no longer the situation:
# e5010-motion.service is stopped while this runs, so both cores are free.
#
# Measured on this machine with the camera service stopped, 6 frames each:
#
#            threads=1   threads=2
#   320x200     2.39 fps    4.76 fps
#   480x300     0.95        1.84
#   640x400     0.49        0.99
#   900x560       -         0.46
#
# Two threads are now a clean 2x. So the default flips, and MB_THREADS still
# overrides it if the camera has to run at the same time.
#
# The window size is the WINDOW size; the renderer scales its internal
# resolution adaptively to hold the frame rate. SPACE switches to progressive
# full-resolution HQ, which is where the quality actually comes from.

cd "$(dirname "$0")" || exit 1

THREADS=${MB_THREADS:-2}
W=${MB_W:-900}
H=${MB_H:-560}
EXP=${MB_EXP:-1}

exec ./mb_soft --exp "$EXP" --width "$W" --height "$H" --threads "$THREADS" "$@"
