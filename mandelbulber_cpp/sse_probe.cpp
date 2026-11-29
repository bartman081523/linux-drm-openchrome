/* sse_probe.cpp - what does 4-wide SIMD buy on THIS cpu, in the distance
 * estimator the whole renderer is built on?
 *
 * WHY
 * ===
 * The CPU is saturated on the target (both cores 99.8/99.2%, mb_soft at 172% of
 * a 200% ceiling). There is no idle core to hand work to, so the only lever is
 * work per pixel. mb_soft marches one ray at a time with scalar float; a Core2
 * has four SSE lanes per instruction, so scalar code leaves three idle on every
 * float op.
 *
 * The number that decides it is ns PER POINT, not per call: vector code that is
 * 2x faster per call for 4 points is 8x slower per point.
 *
 * The kernel lives in sse_probe_kernel.h and is shared with sse_debug.cpp, which
 * is what found the divergence my first attempt had (8e-2 relative on 3.3% of
 * points - a lane taking a different number of iterations, not round-off).
 *
 * Build for the TARGET, not the host:
 *   g++ -std=c++20 -O3 -march=core2 -msse3 ... 
 * -march=native on the build host resolves to znver3 and would emit AVX that
 * the target cannot execute.
 */
#include "sse_probe_kernel.h"
#include <chrono>
#include <cstdio>
#include <vector>

float deScalarReference(float px, float py, float pz, TrapF &t);

namespace {

std::vector<float> grid(size_t &n) {
    std::vector<float> p;
    const int N = 40;
    for (int i = 0; i < N; ++i)
        for (int j = 0; j < N; ++j)
            for (int k = 0; k < N; ++k) {
                p.push_back(-1.5f + 3.0f * i / (N - 1));
                p.push_back(-1.5f + 3.0f * j / (N - 1));
                p.push_back(-1.5f + 3.0f * k / (N - 1));
            }
    n = p.size() / 3;
    return p;
}

}  // namespace

int main() {
    size_t n = 0;
    std::vector<float> pts = grid(n);
    const size_t n4 = n & ~size_t(3);
    std::printf("points %zu (multiple of 4: %zu), iters %d\n\n", n, n4, kIters);

    /* ---- equivalence ---------------------------------------------------- */
    double maxRel = 0.0;
    size_t over = 0;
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
            /* Baseline compiled WITHOUT fast-math, in scalar_nofm.cpp: the
             * in-TU scalar is itself transformed by the flags under test. */
            const float s = deScalarReference(px[k], py[k], pz[k], t);
            const double den = std::max(std::fabs(static_cast<double>(s)), 1e-9);
            const double rel = std::fabs(out[k] - s) / den;
            if (rel > maxRel) maxRel = rel;
            /* Overshoot is the direction that matters: a distance larger than
             * the true one lets the marcher step past the surface, which shows
             * up as holes rather than as slightly different shading. */
            if (out[k] > s) ++over;
        }
    }
    std::printf("equivalence : max rel err %.3e, packed > scalar on %zu of %zu points\n\n",
                maxRel, over, n4);

    /* ---- throughput ------------------------------------------------------ */
    const int reps = 40;
    auto benchScalar = [&]() {
        auto t0 = std::chrono::steady_clock::now();
        float sink = 0.0f;
        int it = 0;
        for (int r = 0; r < reps; ++r)
            for (size_t i = 0; i < n4; ++i) {
                TrapF t;
                sink += deScalar(pts[i * 3], pts[i * 3 + 1], pts[i * 3 + 2], t, it);
            }
        auto t1 = std::chrono::steady_clock::now();
        return std::pair<double, float>(
            std::chrono::duration<double>(t1 - t0).count() / (double(reps) * n4) * 1e9, sink);
    };
    auto benchSse = [&]() {
        auto t0 = std::chrono::steady_clock::now();
        float sink = 0.0f;
        for (int r = 0; r < reps; ++r)
            for (size_t i = 0; i < n4; i += 4) {
                float px[4], py[4], pz[4], out[4];
                int it[4];
                for (int k = 0; k < 4; ++k) {
                    px[k] = pts[(i + k) * 3];
                    py[k] = pts[(i + k) * 3 + 1];
                    pz[k] = pts[(i + k) * 3 + 2];
                }
                TrapF ts[4];
                deSse(px, py, pz, out, ts, it);
                for (int k = 0; k < 4; ++k) sink += out[k];
            }
        auto t1 = std::chrono::steady_clock::now();
        return std::pair<double, float>(
            std::chrono::duration<double>(t1 - t0).count() / (double(reps) * n4) * 1e9, sink);
    };

    auto [nsScalar, sA] = benchScalar();
    auto [nsSse, sB] = benchSse();
    auto [nsScalar2, sC] = benchScalar();
    auto [nsSse2, sD] = benchSse();

    std::printf("%-22s %11s %10s\n", "variant", "ns/point", "speedup");
    std::printf("%-22s %11.2f %10s\n", "scalar (ships today)", nsScalar, "1.00x");
    std::printf("%-22s %11.2f %9.2fx\n", "sse 4-wide", nsSse, nsScalar / nsSse);
    std::printf("%-22s %11.2f %10s\n", "scalar (repeat)", nsScalar2, "");
    std::printf("%-22s %11.2f %9.2fx\n", "sse 4-wide (repeat)", nsSse2, nsScalar2 / nsSse2);
    std::printf("\nsinks %.1f %.1f %.1f %.1f\n", sA, sB, sC, sD);

    const double best = std::max(nsScalar / nsSse, nsScalar2 / nsSse2);
    const double worst = std::min(nsScalar / nsSse, nsScalar2 / nsSse2);
    std::printf("\nspeedup range %.2fx .. %.2fx\n", worst, best);
    std::printf("\n");
    if (worst > 1.5 && maxRel == 0.0)
        std::printf("RESULT sse-worth-it speedup=%.2f-%.2fx exact\n", worst, best);
    else if (worst > 1.5)
        std::printf("RESULT sse-faster-but-not-exact speedup=%.2f-%.2fx maxRel=%.1e\n",
                    worst, best, maxRel);
    else
        std::printf("RESULT not-worth-it speedup=%.2f-%.2fx maxRel=%.1e\n", worst, best, maxRel);
    return 0;
}
