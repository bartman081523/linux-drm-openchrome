/* sse_debug.cpp - find the exact point where the packed DE diverges from the
 * scalar one, and print both internals.
 *
 * A 3.3% disagreement rate is not round-off. Round-off on this formula is
 * ~1e-7 relative; 8e-2 means a lane took a different number of iterations. So
 * the probes are instrumented to report the iteration count and the final r2,
 * which makes the divergence visible instead of inferred.
 */
#include "sse_probe_kernel.h"
#include <cstdint>
#include <cstdio>
#include <cmath>
#include <vector>

int main() {
    // Sweep the same grid the equivalence test uses.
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

    int shown = 0;
    size_t bad = 0;
    for (size_t i = 0; i + 3 < n4; i += 4) {
        float px[4], py[4], pz[4], out[4];
        int itersSse[4];
        for (int k = 0; k < 4; ++k) {
            px[k] = pts[(i + k) * 3];
            py[k] = pts[(i + k) * 3 + 1];
            pz[k] = pts[(i + k) * 3 + 2];
        }
        TrapF ts[4];
        deSse(px, py, pz, out, ts, itersSse);

        for (int k = 0; k < 4; ++k) {
            TrapF t;
            int itersScalar = 0;
            const float s = deScalar(px[k], py[k], pz[k], t, itersScalar);
            const double den = std::max(std::fabs(double(s)), 1e-9);
            const double rel = std::fabs(out[k] - s) / den;
            if (rel > 1e-6) {
                ++bad;
                if (shown < 8) {
                    ++shown;
                    std::printf("point (%.4f,%.4f,%.4f)\n", px[k], py[k], pz[k]);
                    std::printf("  scalar  de=%.6f iters=%d trap=(%.4f,%.4f,%.4f,%.4f)\n",
                                s, itersScalar, t.x, t.y, t.z, t.w);
                    std::printf("  packed  de=%.6f iters=%d trap=(%.4f,%.4f,%.4f,%.4f)\n",
                                out[k], itersSse[k], ts[k].x, ts[k].y, ts[k].z, ts[k].w);
                    std::printf("  rel=%.3e itersDelta=%d\n\n", rel, itersSse[k] - itersScalar);
                }
            }
        }
    }
    std::printf("bad %zu of %zu\n", bad, n4);
    return 0;
}
