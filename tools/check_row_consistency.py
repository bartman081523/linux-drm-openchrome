#!/usr/bin/env python3
"""check_row_consistency.py - did each row report one instant or two?

WHY THIS EXISTS
===============
The first telemetry run produced a row saying "rms 0.1153, gain 1.0239". Those
two numbers cannot both be true: the documented curve maps rms 0.1153 to a gain
of 1.135. The row was not wrong about the audio - it reported two different
instants as if they were one, because the renderer loaded the same atomics twice
per row and the audio thread updated them in between.

That skew also manufactured a fake result: corr(kick, exposure) came out 0.67,
which I then explained as "material covariance". It was the skew. After the fix
the same log gave 0.09. An explanation of an artefact is still an artefact.

This script re-checks the property directly on any log, so the bug cannot come
back unnoticed: recompute what exposure MUST be from the rms and bass recorded
in the SAME row, and compare it with the exposure recorded in that row.

Version 2 of the drive: exposure = 1 + 0.15*t(rms) + 0.05*t(bass).
Written to 4 decimals, so a legitimate row can differ by up to ~1e-4 from the
recomputed value. Anything larger means the row mixed instants (or the curve in
the binary no longer matches the one documented here).
"""

import sys

RMS_FLOOR, RMS_CEIL = 0.030, 0.125
BASS_FLOOR, BASS_CEIL = 0.32, 0.63
W_RMS, W_BASS = 0.15, 0.05


def clamp01(x):
    return 0.0 if x < 0.0 else (1.0 if x > 1.0 else x)


def expected_exposure(rms, bass):
    t_rms = clamp01((rms - RMS_FLOOR) / (RMS_CEIL - RMS_FLOOR))
    t_bass = clamp01((bass - BASS_FLOOR) / (BASS_CEIL - BASS_FLOOR))
    return 1.0 + W_RMS * t_rms + W_BASS * t_bass


def main():
    if len(sys.argv) < 2:
        print("usage: check_row_consistency.py <logfile>")
        return 2

    checked = 0
    bad = 0
    worst = 0.0
    worst_row = None

    with open(sys.argv[1]) as f:
        for lineno, line in enumerate(f, 1):
            p = line.split()
            if len(p) < 6:
                continue
            try:
                # Rounding: exposure is written with %.4f, rms and bass too. So
                # each input carries up to 5e-5 of error, which the 0.15/0.05
                # weights scale down. 2e-4 is a safe bound for an honest row.
                rms = float(p[1])
                exp_ = float(p[3])
                bass = float(p[4])
            except ValueError:
                continue
            checked += 1
            err = abs(exp_ - expected_exposure(rms, bass))
            if err > worst:
                worst = err
                worst_row = lineno
            if err > 2e-4:
                bad += 1

    if checked == 0:
        print("no usable rows")
        return 2

    print(f"rows checked            : {checked}")
    print(f"rows inconsistent       : {bad}")
    print(f"largest deviation       : {worst:.6f}" + (f"  (line {worst_row})" if worst_row else ""))
    print()
    if bad == 0:
        print("RESULT all-rows-consistent")
        return 0
    print("RESULT rows-mixed-instants")
    return 1


if __name__ == "__main__":
    sys.exit(main())
