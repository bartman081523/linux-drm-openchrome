/* scalar_nofm.cpp - the scalar DE compiled WITHOUT fast-math, in its own
 * translation unit.
 *
 * WHY A SEPARATE FILE
 * ===================
 * Under -funsafe-math-optimizations the compiler is allowed to reassociate and
 * to use reciprocal approximations, so the same source can produce different
 * last bits in two places of one translation unit. Comparing "packed" against
 * "scalar" inside a single fast-math build therefore compares against a baseline
 * that has itself moved - which is exactly the trap that made my first
 * equivalence check report 8e-2.
 *
 * The only honest baseline is the scalar code as it is compiled TODAY in
 * mb_soft.cpp (which uses -ffp-contract=fast but not -funsafe-math), in its own
 * TU. This file is that baseline.
 */
#include "sse_probe_kernel.h"

#pragma GCC push_options
#pragma GCC optimize("no-fast-math")
float deScalarReference(float px, float py, float pz, TrapF &t) {
    float zx = px, zy = py, zz = pz;
    float dr = 1.0f;
    float r2 = zx * zx + zy * zy + zz * zz;

    for (int i = 0; i < kIters; ++i) {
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

        const float inv_rho8 = (rho8 > 1e-30f) ? (1.0f / rho8) : 1e30f;
        const float scale = wy * inv_rho8;

        zx = scale * vx + px;
        zy = wx + py;
        zz = scale * vy + pz;
        r2 = zx * zx + zy * zy + zz * zz;
    }

    const float r = std::sqrt(r2);
    return 0.5f * std::log(std::max(r, 1e-5f)) * r / std::max(dr, 1e-5f);
}
#pragma GCC pop_options
