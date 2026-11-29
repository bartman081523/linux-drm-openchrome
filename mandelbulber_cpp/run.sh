#!/bin/sh
# run.sh — starts the Mandelbulber renderer on the local X display.
#
# Why the odd defaults:
#   --threads 1   measured faster than 2 on this box (2.01 vs 0.94 fps at
#                 320x200) because an unrelated camera service holds ~60% of
#                 one of the two cores. On an idle machine use --threads 2.
#   --width/--height are the WINDOW size; the renderer scales its internal
#                 resolution adaptively to keep the frame rate usable.

cd "$(dirname "$0")" || exit 1

THREADS=${MB_THREADS:-1}
W=${MB_W:-900}
H=${MB_H:-560}
EXP=${MB_EXP:-1}

exec ./mb_soft --exp "$EXP" --width "$W" --height "$H" --threads "$THREADS" "$@"
