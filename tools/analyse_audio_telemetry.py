#!/usr/bin/env python3
"""analyse_audio_telemetry.py - is the exposure gain actually driven by the audio?

Input: the file written by mb_soft --audio-log, one line per title update.

Column layout, version 3 (current):
    0 time  1 rms  2 kick  3 exposure  4 bass  5 high
    6 w  7 h  8 dynScale  9 fps  10 ms  11 kickPeak

Version 1 wrote only columns 0..5, version 2 added 6..10. This script reads
whatever is present and says which layout it found, so logs from all three
versions remain analysable.

WHAT THIS CAN SHOW THAT SCREENSHOTS COULD NOT
=============================================
A screenshot comparison failed as evidence: the camera orbits, and orbit alone
moved the window's mean luminance by 27.3% in a control run with audio disabled,
MORE than the 11.9% measured with audio on. So brightness over time says nothing
about the coupling.

THE INVARIANT CHANGED, SO THE TEST HAD TO CHANGE
===============================================
Version 1 of the drive was exposure = 1 + 0.15 * t(rms), a closed-form function
of rms alone. Against that, corr(rms, exposure) == 1.0000 was proof of wiring.

The drive now also takes bass (the slow swell) and high (the rattle sparkle).
corr(rms, exposure) therefore CANNOT be 1.0 any more - it must be below 1 whenever
bass moves independently of rms. Keeping the old assertion would have turned a
correct design into a reported failure, so the test now checks the invariant that
actually holds:

    exposure minus its expected value, computed from rms and bass with the
    documented coefficients, must be zero.

That is stronger than a correlation: it pins the exact arithmetic, not just its
monotonicity. Any coefficient drift, any swapped band, any missing term shows up
as a non-zero residual.

A correlation of 1.0 (v1) and a residual of 0 (v2) are both proof of the wiring,
and unlike brightness neither can be faked by the camera moving.
"""

import sys
import math

# The documented curve, mirrored here on purpose.
# mb_soft.cpp: exposure = 1 + 0.15*t(rms) + 0.05*t(bass)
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
        print("usage: analyse_audio_telemetry.py <logfile>")
        return 2

    rows = []
    with open(sys.argv[1]) as f:
        for line in f:
            p = line.split()
            if len(p) < 6:
                continue
            try:
                rows.append([float(x) for x in p])
            except ValueError:
                continue

    if len(rows) < 5:
        print(f"only {len(rows)} usable lines - run the renderer longer")
        return 2

    t = [r[0] for r in rows]
    rms = [r[1] for r in rows]
    kick = [r[2] for r in rows]
    exp_ = [r[3] for r in rows]
    bass = [r[4] for r in rows]
    high = [r[5] for r in rows]
    has_res = all(len(r) >= 11 for r in rows)
    has_peak = all(len(r) >= 12 for r in rows)

    def mean(v):
        return sum(v) / len(v)

    def stdev(v):
        m = mean(v)
        return math.sqrt(sum((x - m) ** 2 for x in v) / len(v))

    def pearson(a, b):
        ma, mb = mean(a), mean(b)
        num = sum((x - ma) * (y - mb) for x, y in zip(a, b))
        da = math.sqrt(sum((x - ma) ** 2 for x in a))
        db = math.sqrt(sum((y - mb) ** 2 for y in b))
        return num / (da * db) if da and db else 0.0

    print(f"samples        : {len(rows)}  over {t[-1] - t[0]:.1f} s")
    print(f"update rate    : {len(rows) / max(t[-1] - t[0], 1e-9):.2f} Hz")
    print(f"columns        : {len(rows[0])} ({'with render metrics' if has_res else 'audio only'})")
    print()
    print(f"{'':16} {'min':>8} {'max':>8} {'mean':>8} {'stdev':>8}")
    for name, v in (("rms", rms), ("kick", kick), ("exposure", exp_),
                    ("bass", bass), ("high", high)):
        print(f"{name:16} {min(v):8.4f} {max(v):8.4f} {mean(v):8.4f} {stdev(v):8.4f}")

    corr_re = pearson(rms, exp_)
    corr_be = pearson(bass, exp_)
    corr_ke = pearson(kick, exp_)
    corr_bk = pearson(bass, kick)
    corr_hb = pearson(high, bass)

    print()
    print(f"correlation rms  vs exposure : {corr_re:+.4f}")
    print(f"correlation bass vs exposure : {corr_be:+.4f}")
    print(f"correlation kick vs exposure : {corr_ke:+.4f}")
    print(f"correlation bass vs kick     : {corr_bk:+.4f}")
    print(f"correlation high vs bass     : {corr_hb:+.4f}")

    # The exact-arithmetic check.
    resid = [obs - expected_exposure(r, b) for obs, r, b in zip(exp_, rms, bass)]
    max_resid = max(abs(x) for x in resid)
    print()
    print(f"exposure residual vs documented curve: max |err| = {max_resid:.6f}")

    span = max(exp_) - min(exp_)
    print(f"exposure span  : {span:.4f}  ({span * 100:.1f}% brightness variation budget)")

    print()
    ok = True

    # 1. The wiring. exposure is a closed-form function of rms and bass; the
    #    recorded rows must reproduce it exactly (up to the 4 decimals written).
    if max_resid <= 1e-3:
        print("ok   exposure reproduces the rms+bass curve exactly (|err| <= 1e-3)")
    else:
        print(f"FAIL exposure deviates from the documented curve (|err| {max_resid:.6f})")
        ok = False

    # 2. rms must still dominate, or the bass term has quietly taken over.
    if corr_re > 0.90 and corr_re > corr_be:
        print(f"ok   rms is the dominant term (corr {corr_re:+.4f} vs bass {corr_be:+.4f})")
    else:
        print(f"FAIL rms is no longer dominant (corr {corr_re:+.4f} vs bass {corr_be:+.4f})")
        ok = False

    # 3. kick must NOT drive exposure - it drives the highlight flash instead.
    #    If it leaks here, the two paths are crossed.
    if abs(corr_ke) < 0.9:
        print("ok   kick does not leak into exposure (separate path, as designed)")
    else:
        print(f"FAIL kick leaks into exposure (corr {corr_ke:+.4f})")
        ok = False

    # 4. Real movement, not a pinned clamp.
    if span > 0.02:
        print(f"ok   exposure moves ({span * 100:.1f}% span)")
    else:
        print(f"FAIL exposure is nearly pinned ({span * 100:.1f}% span) - curve mismatched")
        ok = False

    # 5. bass and kick are NOT independent and must not be tested as if they
    #    were: synth.hpp computes kick from the bass delta,
    #        kick = clamp(max(kick*0.82, (bass - prevBass) * 3.4), 0, 1)
    #    so kick is the derivative of bass by construction. Asserting low
    #    correlation here was my mistake - the two numbers are allowed to move
    #    together, because one is defined as the change in the other. What must
    #    hold is that they are not IDENTICAL, or the analysis is one number
    #    wearing two names.
    if 0.0 < corr_bk < 0.995:
        print(f"ok   kick is the bass delta, not a copy of bass (corr {corr_bk:+.3f})")
    elif corr_bk >= 0.995:
        print(f"FAIL kick tracks bass 1:1 ({corr_bk:+.3f}) - the delta is not being taken")
        ok = False
    else:
        print(f"NOTE bass and kick anti-correlate ({corr_bk:+.3f})")

    # 6. The high band must carry its own information - it drives the highlight
    #    sparkle, and if it is just a scaled copy of bass the flash is the same
    #    event twice.
    if abs(corr_hb) < 0.9:
        print(f"ok   high is independent of bass (corr {corr_hb:+.3f})")
    else:
        print(f"FAIL high tracks bass ({corr_hb:+.3f}) - the sparkle duplicates the swell")
        ok = False

    # 7. The kick fix. Before it, every block ran two FFTs over the same window,
    #    so the delta feeding kick was always zero and kick could only decay by
    #    the 0.82 factor; the maximum observed was exactly 0.8200 and the mean
    #    was 40% lower than the clean path.
    #
    #    THE THRESHOLD MUST BE CHECKED AGAINST THE RIGHT SIGNAL.
    #    My first version demanded kick >= 0.95 from column 2, which is an
    #    instantaneous sample written at 1.4 Hz while the value decays by 0.82
    #    every 10.7 ms block. It physically cannot reach 0.95 - the check could
    #    not distinguish a working kick from a broken one and reported a failure
    #    that was an artefact of sampling. Column 11 holds the peak over the
    #    whole interval, drained per row, so it is comparable to the block-rate
    #    probe (which measured 1.0000 clean vs 0.8200 broken).
    if has_peak:
        peak = max(r[11] for r in rows)
        print()
        print(f"kick peak over interval      : {peak:.4f}  (block-rate probe: 1.0 clean, 0.82 broken)")
        if peak >= 0.95:
            print(f"ok   kick reaches full scale ({peak:.3f}) - no decay ceiling")
        elif peak <= 0.83:
            print(f"FAIL kick capped at {peak:.3f} - the double-FFT decay is back")
            ok = False
        else:
            print(f"NOTE kick peak {peak:.3f} - between the two hypotheses, sample may be short")
    else:
        print()
        print("skip kick-peak check: this log predates the peak-hold column")

    if has_res:
        w = [int(r[6]) for r in rows]
        h = [int(r[7]) for r in rows]
        sc = [r[8] for r in rows]
        fps = [r[9] for r in rows]
        print()
        print(f"render size    : {min(w)}x{min(h)} .. {max(w)}x{max(h)}")
        print(f"dynScale       : {min(sc):.3f} .. {max(sc):.3f}")
        print(f"fps            : {min(fps):.2f} .. {max(fps):.2f}")
        if max(sc) - min(sc) < 1e-6:
            print(f"NOTE dynScale never moved ({sc[0]:.3f}) - the adaptive path is not running")

    print()
    print("RESULT " + ("audio-drives-picture" if ok else "coupling-problems"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
