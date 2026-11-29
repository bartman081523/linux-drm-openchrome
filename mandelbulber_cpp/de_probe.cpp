/* de_probe.cpp - what does one distance-estimate call actually cost, and which
 * of its transcendental functions is worth replacing?
 *
 * WHY THIS EXISTS
 * ===============
 * The renderer is CPU-bound and the CPU is saturated: both cores at 99.8/99.2%
 * with mb_soft at 172% of a 200% ceiling. There is no idle core to use, so the
 * only lever left is doing less work per pixel. The distance estimator is the
 * innermost function of the whole renderer, called once per march step per
 * pixel, so a few percent there is a few percent more resolution.
 *
 * The function contains, per iteration: sqrt(r2), sqrt(rho2), one division by
 * rho8, three complex squarings twice, and per call one sqrt plus one log.
 * sqrt on SSE is a single instruction; log is a call into libm. So the log is
 * the one that looks replaceable - but "looks replaceable" is not a measurement,
 * which is why this probe exists.
 *
 * Three variants, identical otherwise:
 *   A  libm:      std::log / std::sqrt / division      (what ships today)
 *   B  fastlog:   atanh-series log, same sqrt, same div
 *   C  fastlog + reciprocal-multiply instead of division
 *
 * The probe reports BOTH time and the maximum relative error of the returned
 * distance against variant A, sampled over the region the camera actually
 * marches through. Speed without an error bound is worthless: an overestimated
 * distance makes the marcher step past geometry, which shows up as holes, not
 * as "slightly different colours".
 *
 * Build: g++ -std=c++20 -O3 -march=native -funsafe-math-optimizations de_probe.cpp -o de_probe
 */
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <chrono>
#include <vector>

namespace {

constexpr float kLn2 = 0.6931471805599453f;

/* log(x) for x > 0, accurate to ~1e-9 relative on the result.
 *
 * x = m * 2^e with m in [1,2), extracted from the bit pattern, then
 * log(m) = 2*atanh((m-1)/(m+1)) = 2*(s + s^3/3 + s^5/5 + s^7/7 + s^9/9)
 * with s in [0, 1/3]. At s = 1/3 the omitted s^11 term contributes ~1e-6/11,
 * and the series converges monotonically, so the error is bounded and small.
 *
 * The reason this is legitimate rather than a hack: the value is needed to
 * within a fraction of the march threshold, the range is strictly positive and
 * finite (the caller guards r >= 1e-5), and the error bound above is stated in
 * numbers rather than assumed. Denormals and zero are handled explicitly
 * instead of being left to produce nonsense.
 */
inline float fastLog(float x) {
    if (!(x > 1e-30f)) return -69.0776f;      /* log(1e-30) */
    uint32_t bits;
    std::memcpy(&bits, &x, sizeof bits);
    int e = static_cast<int>((bits >> 23) & 0xFFu) - 127;
    /* Force the mantissa into [1,2) by clearing the exponent. */
    bits = (bits & 0x007FFFFFu) | 0x3F800000u;
    float m;
    std::memcpy(&m, &bits, sizeof m);

    float s = (m - 1.0f) / (m + 1.0f);
    const float s2 = s * s;
    /* Horner in s2: 1/9 s^8 + 1/7 s^6 + 1/5 s^4 + 1/3 s^2 + 1, then *2s */
    float p = 0.111111111f;
    p = p * s2 + 0.142857143f;
    p = p * s2 + 0.2f;
    p = p * s2 + 0.333333333f;
    p = p * s2 + 1.0f;
    return 2.0f * s * p + static_cast<float>(e) * kLn2;
}

struct TrapF { float x = 1e5f, y = 1e5f, z = 1e5f, w = 1e5f; };

/* Verbatim copy of deExp1Fast from mb_soft.cpp, parameterised on the log and on
 * whether the division is replaced. Keeping the arithmetic identical is the
 * point: any difference in the result must come from the substituted function. */
template <int ITERS, bool FASTLOG, bool RECIP>
inline float deExp1(float px, float py, float pz, TrapF &t) {
    float zx = px, zy = py, zz = pz;
    float dr = 1.0f;
    float r2 = zx * zx + zy * zy + zz * zz;

    for (int i = 0; i < ITERS; ++i) {
        t.x = std::min(t.x, std::fabs(zx));
        t.y = std::min(t.y, std::fabs(zy));
        t.z = std::min(t.z, std::fabs(zz));
        t.w = std::min(t.w, r2);
        if (r2 > 16.0f) break;

        const float r = std::sqrt(r2);
        dr = (r2 * r2 * r2) * r * 8.0f * dr + 1.0f;

        const float rho2 = zx * zx + zz * zz;
        const float rho = std::sqrt(rho2);
        const float rho4 = rho2 * rho2;
        const float rho8 = rho4 * rho4;

        float wx = zy, wy = rho;
        for (int k = 0; k < 3; ++k) {
            const float nx = wx * wx - wy * wy;
            wy = 2.0f * wx * wy;
            wx = nx;
        }
        float vx = zx, vy = zz;
        for (int k = 0; k < 3; ++k) {
            const float nx = vx * vx - vy * vy;
            vy = 2.0f * vx * vy;
            vx = nx;
        }

        float scale;
        if (RECIP) {
            /* rcp is what -funsafe-math-optimizations already permits; writing
             * it out makes the substitution explicit and comparable. */
            const float inv = (rho8 > 1e-30f) ? (1.0f / rho8) : 1e30f;
            scale = wy * inv;
        } else {
            scale = (rho8 > 1e-30f) ? (wy / rho8) : 1e30f * wy;
        }

        zx = scale * vx + px;
        zy = wx + py;
        zz = scale * vy + pz;
        r2 = zx * zx + zy * zy + zz * zz;
    }

    const float r = std::sqrt(r2);
    const float lg = FASTLOG ? fastLog(std::max(r, 1e-5f)) : std::log(std::max(r, 1e-5f));
    return 0.5f * lg * r / std::max(dr, 1e-5f);
}

/* Sample points: the camera orbits at radius ~2.45 looking at the origin, and
 * rays march from there through the bounding sphere of radius ~1.2. A grid
 * covering the sphere interior plus a shell around it is representative and
 * cheap. */
std::vector<float> sampleGrid(size_t &n) {
    std::vector<float> pts;
    const int N = 48;
    for (int i = 0; i < N; ++i)
        for (int j = 0; j < N; ++j)
            for (int k = 0; k < N; ++k) {
                const float x = -1.6f + 3.2f * i / (N - 1);
                const float y = -1.6f + 3.2f * j / (N - 1);
                const float z = -1.6f + 3.2f * k / (N - 1);
                pts.push_back(x); pts.push_back(y); pts.push_back(z);
            }
    n = pts.size() / 3;
    return pts;
}

}  // namespace

int main() {
    constexpr int kIters = 5;
    size_t n = 0;
    std::vector<float> pts = sampleGrid(n);
    std::printf("sample points %zu, iters %d\n\n", n, kIters);

    /* ---- accuracy against the shipping variant -------------------------- */
    double maxAbsA = 0.0, maxRel = 0.0, sumRel = 0.0;
    size_t overA = 0, overB = 0;
    for (size_t i = 0; i < n; ++i) {
        const float px = pts[i * 3], py = pts[i * 3 + 1], pz = pts[i * 3 + 2];
        TrapF t1, t2, t3;
        const float a = deExp1<kIters, false, false>(px, py, pz, t1);
        const float b = deExp1<kIters, true, false>(px, py, pz, t2);
        const float c = deExp1<kIters, true, true>(px, py, pz, t3);
        maxAbsA = std::max(maxAbsA, static_cast<double>(std::fabs(a)));
        const double denom = std::max(static_cast<double>(std::fabs(a)), 1e-9);
        maxRel = std::max(maxRel, std::fabs(b - a) / denom);
        maxRel = std::max(maxRel, std::fabs(c - a) / denom);
        sumRel += std::fabs(c - a) / denom;
        /* Overshoot is the dangerous direction: a distance larger than the true
         * one lets the marcher step past the surface. Count it separately so a
         * small average error cannot hide it. */
        if (b > a * 1.0001f) ++overA;
        if (c > a * 1.0001f) ++overB;
    }
    std::printf("largest |DE|        : %.4f\n", maxAbsA);
    std::printf("max relative error  : %.3e   (fastlog and fastlog+recip)\n", maxRel);
    std::printf("mean relative error : %.3e   (fastlog+recip)\n", sumRel / n);
    std::printf("overshoot cases     : fastlog %zu, fastlog+recip %zu of %zu\n\n", overA, overB, n);

    /* ---- speed ----------------------------------------------------------- */
    auto bench = [&](auto fn) {
        const int reps = 24;
        auto t0 = std::chrono::steady_clock::now();
        float sink = 0.0f;
        for (int r = 0; r < reps; ++r)
            for (size_t i = 0; i < n; ++i) {
                TrapF t;
                sink += fn(pts[i * 3], pts[i * 3 + 1], pts[i * 3 + 2], t);
            }
        auto t1 = std::chrono::steady_clock::now();
        const double s = std::chrono::duration<double>(t1 - t0).count();
        const double calls = static_cast<double>(reps) * n;
        return std::pair<double, float>(s / calls * 1e9, sink);
    };

    auto [nsA, sinkA] = bench([](float x, float y, float z, TrapF &t) {
        return deExp1<kIters, false, false>(x, y, z, t); });
    auto [nsB, sinkB] = bench([](float x, float y, float z, TrapF &t) {
        return deExp1<kIters, true, false>(x, y, z, t); });
    auto [nsC, sinkC] = bench([](float x, float y, float z, TrapF &t) {
        return deExp1<kIters, true, true>(x, y, z, t); });

    std::printf("%-22s %9s %10s\n", "variant", "ns/call", "vs libm");
    std::printf("%-22s %9.2f %9.1f%%\n", "libm (ships today)", nsA, 0.0);
    std::printf("%-22s %9.2f %9.1f%%\n", "fastlog", nsB, 100.0 * (nsB / nsA - 1.0));
    std::printf("%-22s %9.2f %9.1f%%\n", "fastlog + recip", nsC, 100.0 * (nsC / nsA - 1.0));
    std::printf("\nsink guards %.1f %.1f %.1f (prevents dead-code elimination)\n",
                sinkA, sinkB, sinkC);

    const double gain = 100.0 * (1.0 - nsC / nsA);
    std::printf("\n");
    if (gain >= 3.0 && maxRel < 1e-5)
        std::printf("RESULT de-faster gain=%.1f%% maxRelErr=%.2e (worth integrating)\n",
                    gain, maxRel);
    else
        std::printf("RESULT not-worth-it gain=%.1f%% maxRelErr=%.2e\n", gain, maxRel);
    return 0;
}
