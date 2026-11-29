/* sse_probe_kernel.h - the scalar DE and its 4-wide packed twin, shared by the
 * benchmark (sse_probe.cpp) and the divergence finder (sse_debug.cpp).
 *
 * Both are instrumented with an iteration counter. That is not decoration: the
 * first version of the packed code disagreed with the scalar one on 3.3% of
 * points by up to 8e-2 relative, which is far outside float round-off (~1e-7).
 * That magnitude can only mean "one lane took a different number of iterations",
 * and an iteration counter is what turns that from a guess into an observation.
 *
 * Plain SSE2 only. _mm_blendv_ps would be SSE4.1, which a Core2 does not have -
 * it compiles on the build host only because -march=native there resolves to a
 * newer core, and a binary built that way dies on the target's first such
 * instruction.
 */
#pragma once
#include <immintrin.h>
#include <cmath>
#include <algorithm>

struct TrapF { float x = 1e5f, y = 1e5f, z = 1e5f, w = 1e5f; };

constexpr int kIters = 5;

inline __m128 abs4(__m128 v) {
    return _mm_and_ps(v, _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF)));
}

inline __m128 blend4(__m128 a, __m128 b, __m128 mask) {
    return _mm_or_ps(_mm_and_ps(mask, b), _mm_andnot_ps(mask, a));
}

/* Scalar reference - verbatim from mb_soft.cpp's deExp1Fast, plus a counter. */
inline float deScalar(float px, float py, float pz, TrapF &t, int &iterCount) {
    float zx = px, zy = py, zz = pz;
    float dr = 1.0f;
    float r2 = zx * zx + zy * zy + zz * zz;
    iterCount = 0;

    for (int i = 0; i < kIters; ++i) {
        t.x = std::min(t.x, std::fabs(zx));
        t.y = std::min(t.y, std::fabs(zy));
        t.z = std::min(t.z, std::fabs(zz));
        t.w = std::min(t.w, r2);
        if (r2 > 16.0f) break;
        ++iterCount;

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

/* Four independent DE evaluations.
 *
 * THE DIVERGENCE RULE, STATED PRECISELY
 * -------------------------------------
 * The scalar loop checks `r2 > 16` at the TOP and breaks, leaving r2 > 16. dr is
 * not touched again. A lane that has escaped must therefore keep its dr frozen,
 * and its z must stop advancing - otherwise it accumulates extra iterations and
 * returns a different distance. My first attempt updated dr for every lane and
 * the equivalence check reported up to 8e-2 relative error on 3.3% of points.
 */
inline void deSse(const float *px, const float *py, const float *pz,
                  float *out, TrapF *t, int *iterCount) {
    __m128 zx = _mm_loadu_ps(px);
    __m128 zy = _mm_loadu_ps(py);
    __m128 zz = _mm_loadu_ps(pz);
    const __m128 cx = zx, cy = zy, cz = zz;
    __m128 dr = _mm_set1_ps(1.0f);
    __m128 r2 = _mm_add_ps(_mm_add_ps(_mm_mul_ps(zx, zx), _mm_mul_ps(zy, zy)), _mm_mul_ps(zz, zz));

    __m128 tx = _mm_set1_ps(1e5f), ty = tx, tz = tx, tw = tx;
    __m128i count = _mm_setzero_si128();

    const __m128 sixteen = _mm_set1_ps(16.0f);
    __m128 alive = _mm_cmple_ps(r2, sixteen);

    for (int i = 0; i < kIters; ++i) {
        tx = _mm_min_ps(tx, abs4(zx));
        ty = _mm_min_ps(ty, abs4(zy));
        tz = _mm_min_ps(tz, abs4(zz));
        tw = _mm_min_ps(tw, r2);

        if (_mm_movemask_ps(alive) == 0) break;
        count = _mm_sub_epi32(count, _mm_castps_si128(alive));  /* -1 per live lane */

        const __m128 r = _mm_sqrt_ps(r2);
        const __m128 drNext = _mm_add_ps(
            _mm_mul_ps(_mm_mul_ps(_mm_mul_ps(_mm_mul_ps(_mm_mul_ps(r2, r2), r2), r),
                                  _mm_set1_ps(8.0f)), dr),
            _mm_set1_ps(1.0f));
        dr = blend4(dr, drNext, alive);

        const __m128 rho2 = _mm_add_ps(_mm_mul_ps(zx, zx), _mm_mul_ps(zz, zz));
        const __m128 rho = _mm_sqrt_ps(rho2);
        const __m128 rho4 = _mm_mul_ps(rho2, rho2);
        const __m128 rho8 = _mm_mul_ps(rho4, rho4);

        __m128 wx = zy, wy = rho;
        for (int k = 0; k < 3; ++k) {
            const __m128 nx = _mm_sub_ps(_mm_mul_ps(wx, wx), _mm_mul_ps(wy, wy));
            wy = _mm_mul_ps(_mm_set1_ps(2.0f), _mm_mul_ps(wx, wy));
            wx = nx;
        }
        __m128 vx = zx, vy = zz;
        for (int k = 0; k < 3; ++k) {
            const __m128 nx = _mm_sub_ps(_mm_mul_ps(vx, vx), _mm_mul_ps(vy, vy));
            vy = _mm_mul_ps(_mm_set1_ps(2.0f), _mm_mul_ps(vx, vy));
            vx = nx;
        }

        const __m128 ok = _mm_cmpgt_ps(rho8, _mm_set1_ps(1e-30f));
        const __m128 inv = blend4(_mm_set1_ps(1e30f),
                                  _mm_div_ps(_mm_set1_ps(1.0f), rho8), ok);
        const __m128 scale = _mm_mul_ps(wy, inv);

        const __m128 nzx = _mm_add_ps(_mm_mul_ps(scale, vx), cx);
        const __m128 nzy = _mm_add_ps(wx, cy);
        const __m128 nzz = _mm_add_ps(_mm_mul_ps(scale, vy), cz);
        zx = blend4(zx, nzx, alive);
        zy = blend4(zy, nzy, alive);
        zz = blend4(zz, nzz, alive);

        r2 = _mm_add_ps(_mm_add_ps(_mm_mul_ps(zx, zx), _mm_mul_ps(zy, zy)), _mm_mul_ps(zz, zz));
        alive = _mm_and_ps(alive, _mm_cmple_ps(r2, sixteen));
    }

    const __m128 r = _mm_sqrt_ps(r2);
    float rv[4], drv[4];
    int cv[4];
    _mm_storeu_ps(rv, r);
    _mm_storeu_ps(drv, dr);
    _mm_storeu_si128(reinterpret_cast<__m128i *>(cv), count);
    float ax[4], ay[4], az[4], aw[4];
    _mm_storeu_ps(ax, tx);
    _mm_storeu_ps(ay, ty);
    _mm_storeu_ps(az, tz);
    _mm_storeu_ps(aw, tw);

    for (int k = 0; k < 4; ++k) {
        out[k] = 0.5f * std::log(std::max(rv[k], 1e-5f)) * rv[k] / std::max(drv[k], 1e-5f);
        t[k].x = ax[k]; t[k].y = ay[k]; t[k].z = az[k]; t[k].w = aw[k];
        iterCount[k] = -cv[k];
    }
}
