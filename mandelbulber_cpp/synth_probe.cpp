/* synth_probe.cpp — does the Aztec synth actually produce signal and analysis?
 *
 * WHY THIS EXISTS
 * ===============
 * Before wiring audio into a renderer it is worth knowing three numbers the
 * code claims but does not prove:
 *
 *   1. peak and rms of the generated signal - "the synth makes sound" is a
 *      measurement, not a comment
 *   2. whether the four analysis bands actually separate, i.e. bass responds to
 *      the kick and high responds to the bells/hi-hat, rather than all four
 *      being the same smoothed rms
 *   3. the range rms occupies, because the visual exposure curve in mb_soft.cpp
 *      was written against an ASSUMED range of 0.02..0.35 and has to be checked
 *      against the real one
 *
 * The third point is the reason this program exists. If the real rms sits at
 * 0.5 with excursions to 0.9, an exposure curve tuned for 0.02..0.35 is pinned
 * at its clamp and the "audio-reactive" picture is just permanently 15% brighter.
 * That would look like it works while doing nothing.
 *
 * Build: g++ -O2 -std=c++20 synth_probe.cpp -o synth_probe
 */

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

#include "synth.hpp"

int main() {
    mb::AztecSynth s;

    const int block = 512;
    const int blocks = 400;                       /* ~4.3 s of audio */
    std::vector<float> buf(static_cast<size_t>(block) * 2);

    double peak = 0.0, sumSq = 0.0;
    long n = 0;

    double bassMin = 1e9, bassMax = -1e9;
    double highMin = 1e9, highMax = -1e9;
    double kickMax = 0.0;
    double rmsMin = 1e9, rmsMax = -1e9;
    double lowSum = 0, highSum = 0;

    for (int b = 0; b < blocks; ++b) {
        s.renderBlock(buf.data(), block, false);
        for (int i = 0; i < block; ++i) {
            float l = buf[i * 2], r = buf[i * 2 + 1];
            double m = 0.5 * (l + r);
            peak = std::max(peak, std::fabs(m));
            sumSq += m * m;
            ++n;
            s.pushAnalysisFrame(l, r);
        }
        s.updateFFT();
        mb::AudioBands a = s.getBands();

        bassMin = std::min(bassMin, (double)a.bass);
        bassMax = std::max(bassMax, (double)a.bass);
        highMin = std::min(highMin, (double)a.high);
        highMax = std::max(highMax, (double)a.high);
        kickMax = std::max(kickMax, (double)a.kick);
        rmsMin = std::min(rmsMin, (double)a.rms);
        rmsMax = std::max(rmsMax, (double)a.rms);
        lowSum += a.bass + a.lowMid;
        highSum += a.highMid + a.high;
    }

    const double rms = std::sqrt(sumSq / (double)n);

    std::printf("=== signal ===\n");
    std::printf("  samples      : %ld (%.2f s at %d Hz)\n", n,
                (double)n / mb::kSampleRate, mb::kSampleRate);
    std::printf("  peak         : %.4f\n", peak);
    std::printf("  rms          : %.4f\n", rms);
    std::printf("  headroom     : %.1f dB below full scale\n",
                20.0 * std::log10(1.0 / std::max(peak, 1e-9)));

    std::printf("\n=== analysis bands ===\n");
    std::printf("  bass   range : %.4f .. %.4f\n", bassMin, bassMax);
    std::printf("  high   range : %.4f .. %.4f\n", highMin, highMax);
    std::printf("  kick   max   : %.4f\n", kickMax);
    std::printf("  rms    range : %.4f .. %.4f\n", rmsMin, rmsMax);
    std::printf("  low energy   : %.3f   high energy : %.3f   ratio %.2f\n",
                lowSum / blocks, highSum / blocks,
                (lowSum > 0) ? highSum / lowSum : 0.0);

    std::printf("\n=== checks ===\n");
    int fail = 0;
    auto chk = [&](bool ok, const char *what, const char *detail) {
        std::printf("  %-4s %-34s %s\n", ok ? "ok" : "FAIL", what, detail);
        if (!ok) ++fail;
    };

    chk(peak > 0.05, "signal is audible", peak > 0.05 ? "peak above 0.05" : "silent");
    chk(peak <= 1.0, "no clipping", peak <= 1.0 ? "peak within full scale" : "exceeds 1.0");
    chk(bassMax - bassMin > 0.05, "bass band moves", "bass is not a constant");
    chk(highMax - highMin > 0.02, "high band moves", "high is not a constant");
    chk(kickMax > 0.05, "kick detector fires", kickMax > 0.05 ? "yes" : "never triggered");

    /* The exposure curve in mb_soft assumes rms lives around 0.02..0.35.
     * Report whether that is true instead of pretending. */
    bool rangeOk = (rmsMin >= 0.0 && rmsMax <= 0.60 && rmsMax > 0.03);
    std::printf("  %-4s %-34s observed %.3f..%.3f (curve designed for 0.02..0.35)\n",
                rangeOk ? "ok" : "NOTE", "rms range vs exposure curve", rmsMin, rmsMax);

    std::printf("\nRESULT %s peak=%.4f rms=%.4f kickMax=%.4f rmsRange=%.3f..%.3f\n",
                fail ? "problems" : "synth-ok", peak, rms, kickMax, rmsMin, rmsMax);
    return fail ? 1 : 0;
}
