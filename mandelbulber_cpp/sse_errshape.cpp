/* sse_errshape.cpp - is the packed DE error structural, or is it the escape
 * boundary flipping?
 *
 * WHY THIS MATTERS MORE THAN THE MAXIMUM
 * ======================================
 * The packed version disagrees with the no-fast-math scalar baseline by up to
 * 4e-2 relative. A maximum alone cannot decide anything:
 *
 *   - If the error is concentrated on points whose r2 sits ON the r2>16 escape
 *     threshold, it is a one-iteration difference. The two implementations then
 *     return distances from adjacent iterates, which is invisible in an image
 *     because both are valid lower bounds of the same field.
 *   - If it is spread across interior points, the packing changed the field
 *     itself and the marcher will step differently, which shows up as holes.
 *
 * So this reports the error distribution AND, for the differing points, how
 * close their final r2 was to 16. That is the observation that separates the two
 * explanations.
 */
#include "sse_probe_kernel.h"
#include <cstdio>
#include <cmath>
#include <vector>
#include <algorithm>

float deScalarReference(float px, float py, float pz, TrapF &t);

/* Scalar, no fast math, but reporting the final r2 and iteration count. */
static float deRefR2(float px, float py, float pz, float &r2Out, int &iters) {
    float zx = px, zy = py, zz = pz;
    float dr = 1.0f;
    float r2 = zx * zx + zy * zy + zz * zz;
    iters = 0;
    TrapF dummy;
    (void)dummy;
    for (int i = 0; i < kIters; ++i) {
        if (r2 > 16.0f) break;
        ++iters;
        const float r = std::sqrt(r2);
        dr = (r2 * r2 * r2) * r * 8.0f * dr + 1.0f;
        const float rho2 = zx * zx + zz * zz;
        const float rho = std::sqrt(rho2);
        const float rho4 = rho2 * rho2;
        const float rho8 = rho4 * rho4;
        float wx = zy, wy = rho;
        for (int k = 0; k < 3; ++k) {
            const float nx = wx * wx - wy * wy; wy = 2.0f * wx * wy; wx = nx;
        }
        float vx = zx, vy = zz;
        for (int k = 0; k < 3; ++k) {
            const float nx = vx * vx - vy * vy; vy = 2.0f * vx * vy; vx = nx;
        }
        const float inv = (rho8 > 1e-30f) ? (1.0f / rho8) : 1e30f;
        const float scale = wy * inv;
        zx = scale * vx + px; zy = wx + py; zz = scale * vy + pz;
        r2 = zx * zx + zy * zy + zz * zz;
    }
    r2Out = r2;
    const float r = std::sqrt(r2);
    return 0.5f * std::log(std::max(r, 1e-5f)) * r / std::max(dr, 1e-5f);
}

int main() {
    const int N = 40;
    std::vector<float> pts;
    for (int i = 0; i < N; ++i)
        for (int j = 0; j < N; ++j)
            for (int k = 0; k < N; ++k) {
                pts.push_back(-1.5f + 3.0f * i / (N - 1));
                pts.push_back(-1.5f + 3.0f * j / (N - 1));
                pts.push_back(-1.5f + 3.0f * k / (N - 1));
            }
    const size_t n = pts.size() / 3;
    const size_t n4 = n & ~size_t(3);

    /* Buckets of relative error. */
    const double edges[] = {1e-7, 1e-6, 1e-5, 1e-4, 1e-3, 1e-2, 1e-1, 1.0};
    int bucket[8] = {0};
    int total = 0;
    int nearEscape = 0;      /* differing points whose reference r2 is within 1% of 16 */
    int farFromEscape = 0;

    for (size_t i = 0; i + 3 < n4; i += 4) {
        float px[4], py[4], pz[4], out[4];
        int itSse[4];
        for (int k = 0; k < 4; ++k) {
            px[k] = pts[(i + k) * 3];
            py[k] = pts[(i + k) * 3 + 1];
            pz[k] = pts[(i + k) * 3 + 2];
        }
        TrapF ts[4];
        deSse(px, py, pz, out, ts, itSse);
        for (int k = 0; k < 4; ++k) {
            TrapF t;
            const float s = deScalarReference(px[k], py[k], pz[k], t);
            float r2ref;
            int iters;
            deRefR2(px[k], py[k], pz[k], r2ref, iters);
            const double den = std::max(std::fabs(static_cast<double>(s)), 1e-9);
            const double rel = std::fabs(out[k] - s) / den;
            ++total;
            for (int b = 0; b < 8; ++b)
                if (rel <= edges[b]) { ++bucket[b]; break; }
            if (rel > 1e-7) {
                if (std::fabs(r2ref - 16.0f) < 0.16f) ++nearEscape;
                else ++farFromEscape;
            }
        }
    }

    std::printf("points %d\n\n", total);
    std::printf("relative error distribution\n");
    double cum = 0;
    for (int b = 0; b < 8; ++b) {
        cum += bucket[b];
        std::printf("  <= %8.0e : %7d  (%6.2f%%, cumulative %6.2f%%)\n",
                    edges[b], bucket[b], 100.0 * bucket[b] / total, 100.0 * cum / total);
    }
    std::printf("\nof the %d differing points:\n", nearEscape + farFromEscape);
    std::printf("  final r2 within 1%% of the 16.0 escape threshold : %d\n", nearEscape);
    std::printf("  elsewhere                                        : %d\n", farFromEscape);

    std::printf("\n");
    if (cum / total > 0.999 && nearEscape > 0.8 * (nearEscape + farFromEscape))
        std::printf("RESULT differences-are-boundary-flips (invisible: adjacent iterate)\n");
    else if (cum / total > 0.999)
        std::printf("RESULT differences-small-but-not-only-boundary\n");
    else
        std::printf("RESULT structural-divergence-investigate\n");
    return 0;
}
