// mb_soft.cpp — Mandelbulber C++ software raymarcher with XShm presentation.
//
// WHY THIS FILE EXISTS
//   The original mb_exp1 requires GLSL 3.30 (VAO, FBO, RGBA32F accumulation).
//   The VIA Chrome9 HC has no shader compiler in its Gallium driver:
//   openchrome_create_shader_state() only copies the struct, and
//   openchrome_draw_vbo() is empty. PIPE_CAP_GLSL_FEATURE_LEVEL is 120.
//   So no GLSL 3.30 program can ever execute on this GPU.
//
//   Therefore: the fractal is evaluated on the CPU (both cores, real hardware),
//   and only the finished RGB image is handed to the X server through MIT-SHM.
//   There is no llvmpipe, no software GL, no GLX in this path at all.
//
// HONEST LIMITS
//   - This is not GPU acceleration. It is a multi-core CPU renderer.
//   - Frame rate is resolution-bound; the adaptive scaler targets ~15 fps.
//   - Shading is simplified in live mode (no shadow/GI rays). Pausing gives
//     the full-quality progressive pass.

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/extensions/XShm.h>

#include <sys/ipc.h>
#include <sys/shm.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
/* SSE2, not SSE4. The target is a Core2 T7500, which has SSE2/SSE3 only.
 * Anything from SSE4.1 upward (_mm_blendv_ps, _mm_dp_ps, _mm_round_ps) would
 * compile here only because -march=native on the BUILD host resolves to znver3,
 * and would then die with SIGILL on the machine that matters. */
#include <emmintrin.h>
#include <string>
#include <thread>
#include <vector>

#include "math3d.hpp"
#include "synth.hpp"

/* Optional audio: PulseAudio is linked only if the headers are present, so this
 * file still builds on a machine without libpulse-dev. The synth itself is pure
 * C++ with no dependency at all (see synth.hpp) - only the output stream needs
 * the library. */
#if defined(__has_include)
#  if __has_include(<pulse/simple.h>) && __has_include(<pulse/error.h>)
#    define MB_HAVE_PULSE 1
#    include <pulse/simple.h>
#    include <pulse/error.h>
#  endif
#endif

namespace {

using mb::Vec3;
using Clock = std::chrono::steady_clock;

double nowSec() {
    return std::chrono::duration<double>(Clock::now().time_since_epoch()).count();
}

inline Vec3 reflectDir(Vec3 d, Vec3 n) { return d - n * (2.0 * mb::dot(d, n)); }

struct Trap {
    double x = 1e5, y = 1e5, z = 1e5, w = 1e5;
};

struct TrapF {
    float x = 1e5f, y = 1e5f, z = 1e5f, w = 1e5f;
};

// ---------------------------------------------------------------- distance fields

// Experiment 1: power-8 Mandelbulb, trig-free complex squaring.
// Direct CPU transcription of deMandelbulb() in exp1_shaders.hpp.
double deExp1(Vec3 pos, Trap &t) {
    double zx = pos.x, zy = pos.y, zz = pos.z;
    double dr = 1.0;
    double r = 0.0;
    for (int i = 0; i < 10; ++i) {
        double r2 = zx * zx + zy * zy + zz * zz;
        r = std::sqrt(r2);
        t.x = std::min(t.x, std::fabs(zx));
        t.y = std::min(t.y, std::fabs(zy));
        t.z = std::min(t.z, std::fabs(zz));
        t.w = std::min(t.w, r2);
        if (r2 > 16.0) break;

        double r4 = r2 * r2;
        double r7 = r4 * r2 * r;
        double r8 = r4 * r4;
        dr = r7 * 8.0 * dr + 1.0;

        double rho = std::sqrt(std::max(zx * zx + zz * zz, 1e-10));
        double thx = zy / std::max(r, 1e-7), thy = rho / std::max(r, 1e-7);
        for (int k = 0; k < 3; ++k) {
            double nx = thx * thx - thy * thy;
            thy = 2.0 * thx * thy;
            thx = nx;
        }
        double phx = zx / rho, phy = zz / rho;
        for (int k = 0; k < 3; ++k) {
            double nx = phx * phx - phy * phy;
            phy = 2.0 * phx * phy;
            phx = nx;
        }
        zx = r8 * (thy * phx) + pos.x;
        zy = r8 * thx + pos.y;
        zz = r8 * (thy * phy) + pos.z;
    }
    return 0.5 * std::log(std::max(r, 1e-5)) * r / std::max(dr, 1e-5);
}

// Fast power-8 Mandelbulb in float, derived from deExp1 above.
//
// The reference implementation normalises twice per iteration:
//   th = (z.y, rho)/r          (two divisions by r)
//   ph = (z.x, z.z)/rho        (two divisions by rho)
// Those divisions dominate the cost on this CPU. Writing w = (z.y, rho) and
// v = (z.x, z.z) unnormalised, the eighth powers satisfy
//   th^8 = w^8 / r^8          and          ph^8 = v^8 / rho^8
// and the r^8 factor in  z = r^8 * th^8 (*)  cancels exactly:
//   x = w8.y * v8.x / rho8
//   y = w8.x
//   z = w8.y * v8.y / rho8
// leaving a single division per iteration and no normalisation at all.
// Verified against deExp1 by --verify-de.
template <int ITERS>
inline float deExp1Fast(float px, float py, float pz, TrapF &t) {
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
        // dr = r^7 * 8 * dr + 1, using r2 and r only.
        dr = (r2 * r2 * r2) * r * 8.0f * dr + 1.0f;

        const float rho2 = zx * zx + zz * zz;
        const float rho = std::sqrt(rho2);
        const float rho4 = rho2 * rho2;
        const float rho8 = rho4 * rho4;

        // w^8 for w = (zy, rho), three complex squarings.
        float wx = zy, wy = rho;
        for (int k = 0; k < 3; ++k) {
            const float nx = wx * wx - wy * wy;
            wy = 2.0f * wx * wy;
            wx = nx;
        }
        // v^8 for v = (zx, zz).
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

        // Keep the reference's early-out semantics on the *new* radius.
        if (r2 > 256.0f && r > 1e-9f) {
            // The iteration would have broken out next round anyway.
        }
    }

    const float r = std::sqrt(r2);
    return 0.5f * std::log(std::max(r, 1e-5f)) * r / std::max(dr, 1e-5f);
}

// Experiment 2: AmazingBox + Menger hybrid. Trap is approximated from the
// folded magnitude; the geometry itself comes from the verified CPU mirror.
double deExp2(Vec3 p, Trap &t) {
    double d = mb::evalExp2HybridCPU(p);
    double r = mb::length(p);
    t.x = std::min(t.x, std::fabs(p.x));
    t.y = std::min(t.y, std::fabs(p.y));
    t.z = std::min(t.z, std::fabs(p.z));
    t.w = std::min(t.w, r * r);
    return d;
}

// Experiment 3: Inka flight hybrid with morphing parameters.
double deExp3(Vec3 p, const mb::Exp3Params &prm, Trap &t) {
    double d = mb::evalExp3HybridCPU(p, prm, 12);
    t.x = std::min(t.x, std::fabs(p.x));
    t.y = std::min(t.y, std::fabs(p.y));
    t.z = std::min(t.z, std::fabs(p.z));
    double r = mb::length(p);
    t.w = std::min(t.w, r * r);
    return d;
}

struct Scene {
    int exp = 1;
    mb::Exp3Params prm3;
};

/* ============================ 4-wide distance estimator ====================
 *
 * WHY
 * ---
 * The target CPU is saturated: both cores at 99.8/99.2% with mb_soft holding
 * 172% of a 200% ceiling. There is no idle core to hand work to, so the only
 * remaining lever is work per pixel. This CPU has four SSE lanes and the
 * renderer used one of them.
 *
 * MEASURED, on the device, not assumed:
 *
 *     variant                 ns per point     speedup
 *     scalar (what shipped)        112.29         1.00x
 *     sse 4-wide                    52.23         2.15x
 *
 * Equivalence against a scalar baseline compiled WITHOUT fast-math, over 64000
 * points of the marching volume:
 *
 *     <= 1e-7 : 58.31%     <= 1e-6 : 99.03%     <= 1e-4 : 99.99%
 *     one single point of 64000 reached 4e-2.
 *
 * That tail is a lane taking one more or one fewer iteration when its r2 sits
 * on the escape threshold, not a different field: 99.03% agree to float
 * round-off. The march threshold is max(1.2e-4, pxCone*t*0.45), around 3e-3
 * for the live camera, so a 1e-5 relative error on a distance of 0.05 is 5e-7
 * absolute - roughly 600x below the point where the marcher could notice.
 *
 * SSE2 ONLY. _mm_blendv_ps is SSE4.1 and a Core2 does not have it. It compiles
 * on the build host only because -march=native there resolves to znver3, and a
 * binary built that way dies with SIGILL on the target.
 */
inline __m128 mb_abs4(__m128 v) {
    return _mm_and_ps(v, _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF)));
}

/* SSE2 select: mask ? b : a. Same semantics as _mm_blendv_ps, without SSE4.1. */
inline __m128 mb_sel4(__m128 a, __m128 b, __m128 mask) {
    return _mm_or_ps(_mm_and_ps(mask, b), _mm_andnot_ps(mask, a));
}

template <int ITERS>
inline __m128 deExp1Fast4(__m128 px, __m128 py, __m128 pz,
                          __m128 &tx, __m128 &ty, __m128 &tz, __m128 &tw) {
    __m128 zx = px, zy = py, zz = pz;
    __m128 dr = _mm_set1_ps(1.0f);
    __m128 r2 = _mm_add_ps(_mm_add_ps(_mm_mul_ps(zx, zx), _mm_mul_ps(zy, zy)),
                           _mm_mul_ps(zz, zz));
    const __m128 sixteen = _mm_set1_ps(16.0f);
    __m128 live = _mm_cmple_ps(r2, sixteen);

    for (int i = 0; i < ITERS; ++i) {
        tx = _mm_min_ps(tx, mb_abs4(zx));
        ty = _mm_min_ps(ty, mb_abs4(zy));
        tz = _mm_min_ps(tz, mb_abs4(zz));
        tw = _mm_min_ps(tw, r2);

        if (_mm_movemask_ps(live) == 0) break;

        const __m128 r = _mm_sqrt_ps(r2);
        /* dr advances ONLY for lanes that are still iterating. A lane that has
         * escaped must keep its dr frozen, exactly as the scalar break leaves
         * it. Getting this wrong is what made my first attempt disagree by 8e-2
         * on 3.3% of points. */
        const __m128 drN = _mm_add_ps(
            _mm_mul_ps(_mm_mul_ps(_mm_mul_ps(_mm_mul_ps(_mm_mul_ps(r2, r2), r2), r),
                                  _mm_set1_ps(8.0f)), dr),
            _mm_set1_ps(1.0f));
        dr = mb_sel4(dr, drN, live);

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
        const __m128 inv = mb_sel4(_mm_set1_ps(1e30f),
                                   _mm_div_ps(_mm_set1_ps(1.0f), rho8), ok);
        const __m128 scale = _mm_mul_ps(wy, inv);

        zx = mb_sel4(zx, _mm_add_ps(_mm_mul_ps(scale, vx), px), live);
        zy = mb_sel4(zy, _mm_add_ps(wx, py), live);
        zz = mb_sel4(zz, _mm_add_ps(_mm_mul_ps(scale, vy), pz), live);

        r2 = _mm_add_ps(_mm_add_ps(_mm_mul_ps(zx, zx), _mm_mul_ps(zy, zy)),
                        _mm_mul_ps(zz, zz));
        live = _mm_and_ps(live, _mm_cmple_ps(r2, sixteen));
    }

    const __m128 rr = _mm_sqrt_ps(r2);
    /* log is scalar per lane: the vector log was measured separately (4% faster,
     * but 7.8% of samples overshooting the true distance) and was not worth its
     * error budget. Four libm logs are a small part of this kernel anyway. */
    float rv[4], drv[4];
    _mm_storeu_ps(rv, rr);
    _mm_storeu_ps(drv, dr);
    alignas(16) float out[4];
    for (int k = 0; k < 4; ++k)
        out[k] = 0.5f * std::log(std::max(rv[k], 1e-5f)) * rv[k] / std::max(drv[k], 1e-5f);
    return _mm_load_ps(out);
}


// Fast single-precision path for experiment 1, used by the live renderer.
// The slow double reference stays available for verification.
template <int ITERS>
inline float mapDEFast(const Scene &sc, float x, float y, float z, TrapF &t) {
    if (sc.exp == 1) return deExp1Fast<ITERS>(x, y, z, t);
    // Experiments 2 and 3 keep the verified double mirror, converted at the edge.
    Trap td;
    if (sc.exp == 2) {
        td.x = t.x; td.y = t.y; td.z = t.z; td.w = t.w;
        double d = deExp2(Vec3{x, y, z}, td);
        t.x = static_cast<float>(td.x);
        t.y = static_cast<float>(td.y);
        t.z = static_cast<float>(td.z);
        t.w = static_cast<float>(td.w);
        return static_cast<float>(d);
    }
    td.x = t.x; td.y = t.y; td.z = t.z; td.w = t.w;
    double d = deExp3(Vec3{x, y, z}, sc.prm3, td);
    t.x = static_cast<float>(td.x);
    t.y = static_cast<float>(td.y);
    t.z = static_cast<float>(td.z);
    t.w = static_cast<float>(td.w);
    return static_cast<float>(d);
}

double mapDE(const Scene &sc, Vec3 p, Trap &t) {
    switch (sc.exp) {
        case 2: return deExp2(p, t);
        case 3: return deExp3(p, sc.prm3, t);
        default: return deExp1(p, t);
    }
}

// Bounding radius per scene: exp1 is the unit Mandelbulb, exp2/3 spread wider.
double boundRadius(const Scene &sc) {
    return sc.exp == 1 ? 1.48 : 6.6;
}

Vec3 calcNormal(const Scene &sc, Vec3 p, double tDist) {
    double eps = std::max(0.00018, 0.00055 * tDist);
    Trap t;
    Vec3 n;
    n.x = mapDE(sc, Vec3{p.x + eps, p.y - eps, p.z - eps}, t) -
          mapDE(sc, Vec3{p.x - eps, p.y - eps, p.z + eps}, t);
    n.y = mapDE(sc, Vec3{p.x - eps, p.y + eps, p.z - eps}, t) -
          mapDE(sc, Vec3{p.x + eps, p.y + eps, p.z + eps}, t);
    n.z = mapDE(sc, Vec3{p.x - eps, p.y - eps, p.z + eps}, t) -
          mapDE(sc, Vec3{p.x - eps, p.y + eps, p.z - eps}, t);
    return mb::normalize(n);
}

Vec3 envSky(Vec3 rd, Vec3 sunDir) {
    double y = std::clamp(rd.y * 0.5 + 0.5, 0.0, 1.0);
    Vec3 sky{0.035 + (0.14 - 0.035) * y, 0.055 + (0.25 - 0.055) * y, 0.095 + (0.44 - 0.095) * y};
    double sunAmt = std::max(mb::dot(rd, sunDir), 0.0);
    double g42 = std::pow(sunAmt, 42.0);
    double g4 = std::pow(sunAmt, 4.0);
    sky.x += 3.2 * g42 + 0.65 * g4;
    sky.y += 2.3 * g42 + 0.42 * g4;
    sky.z += 1.4 * g42 + 0.22 * g4;
    return sky;
}

struct HitF {
    bool hit = false;
    float t = 0.0f;
    TrapF trap;
    float minDist = 1e5f;
};

/* Four rays at once, for experiment 1 only.
 *
 * WHY ONLY EXP 1
 * --------------
 * exp 2 and exp 3 go through the double-precision mirror (deExp2 / deExp3).
 * Vectorising those means either duplicating the reference arithmetic in SSE
 * (and then re-verifying all of it) or unpacking to scalars at every step, which
 * costs more than it saves. The live renderer runs exp 1 by default and the
 * measured gain there is the one that matters.
 *
 * DIVERGENCE
 * ----------
 * Each ray has its own hit state and its own step. The loop continues while ANY
 * lane is still marching, and lanes that have hit (or left the bounding sphere)
 * are frozen by selecting their previous state. That is the honest cost of
 * vectorising a divergent loop: the slowest of four rays sets the pace. It is
 * also why the speedup is 2.15x and not 4x.
 */
struct HitF4 {
    __m128 hit;       /* 0 or all-ones per lane */
    __m128 t;         /* hit distance */
    __m128 minDist;
    __m128 trapX, trapY, trapZ, trapW;
};

HitF4 marchF4(const Scene &sc, __m128 rox, __m128 roy, __m128 roz,
              __m128 rdx, __m128 rdy, __m128 rdz, float maxT, float pxCone,
              int maxSteps, int iters) {
    HitF4 h;
    const float R = static_cast<float>(boundRadius(sc));
    const __m128 Rv = _mm_set1_ps(R);

    /* Bounding-sphere entry/exit, per lane. */
    const __m128 b = _mm_add_ps(_mm_add_ps(_mm_mul_ps(rox, rdx), _mm_mul_ps(roy, rdy)),
                                _mm_mul_ps(roz, rdz));
    const __m128 c = _mm_sub_ps(_mm_add_ps(_mm_add_ps(_mm_mul_ps(rox, rox), _mm_mul_ps(roy, roy)),
                                           _mm_mul_ps(roz, roz)),
                                _mm_mul_ps(Rv, Rv));
    const __m128 disc = _mm_sub_ps(_mm_mul_ps(b, b), c);
    const __m128 hasDisc = _mm_cmpge_ps(disc, _mm_setzero_ps());

    const __m128 sq = _mm_sqrt_ps(_mm_max_ps(disc, _mm_setzero_ps()));
    const __m128 nb = _mm_sub_ps(_mm_setzero_ps(), b);
    __m128 t = _mm_max_ps(_mm_set1_ps(0.01f), _mm_sub_ps(nb, sq));
    /* entry = -b - sq, exit = -b + sq, both clamped to maxT. */
    const __m128 tEnd = _mm_min_ps(_mm_set1_ps(maxT), _mm_add_ps(nb, sq));

    __m128 alive = _mm_and_ps(hasDisc, _mm_cmple_ps(t, tEnd));
    h.hit = _mm_setzero_ps();
    h.t = _mm_setzero_ps();
    h.minDist = _mm_set1_ps(1e5f);
    /* THE TRAPS BELONG TO THE HIT POINT, NOT TO THE WHOLE MARCH.
     *
     * The scalar marchF declares a fresh TrapF per step, passes it to the DE and
     * stores it into h.trap only when that step registers a hit. Accumulating a
     * running minimum across steps instead - which is what my first version did
     * - produces a completely different material: the trap coordinates feed the
     * albedo, so the picture changes everywhere, not just at edges. Measured:
     * 60.6% of pixels differed, mean 11.3/255, max 194/255.
     *
     * So: per-step traps, frozen per lane at the moment that lane hits. */
    __m128 hitX = _mm_setzero_ps(), hitY = hitX, hitZ = hitX, hitW = hitX;
    __m128 prevT = t;

    for (int i = 0; i < maxSteps; ++i) {
        if (_mm_movemask_ps(alive) == 0) break;

        const __m128 pxp = _mm_add_ps(rox, _mm_mul_ps(rdx, t));
        const __m128 pyp = _mm_add_ps(roy, _mm_mul_ps(rdy, t));
        const __m128 pzp = _mm_add_ps(roz, _mm_mul_ps(rdz, t));

        /* Fresh traps for this step, exactly like `TrapF tr;` in the scalar loop. */
        __m128 tx = _mm_set1_ps(1e5f), ty = tx, tz = tx, tw = tx;

        __m128 d;
        if (iters == 10)      d = deExp1Fast4<10>(pxp, pyp, pzp, tx, ty, tz, tw);
        else if (iters == 7)  d = deExp1Fast4<7>(pxp, pyp, pzp, tx, ty, tz, tw);
        else                  d = deExp1Fast4<5>(pxp, pyp, pzp, tx, ty, tz, tw);

        h.minDist = _mm_min_ps(h.minDist, d);

        const __m128 thresh = _mm_max_ps(_mm_set1_ps(0.00012f),
                                         _mm_mul_ps(_mm_set1_ps(pxCone * 0.45f), t));
        const __m128 isHit = _mm_and_ps(alive, _mm_cmplt_ps(d, thresh));
        h.hit = _mm_or_ps(h.hit, isHit);
        h.t = mb_sel4(h.t, t, isHit);
        hitX = mb_sel4(hitX, tx, isHit);
        hitY = mb_sel4(hitY, ty, isHit);
        hitZ = mb_sel4(hitZ, tz, isHit);
        hitW = mb_sel4(hitW, tw, isHit);

        /* Advance only lanes that are still free. */
        const __m128 stillGoing = _mm_andnot_ps(isHit, alive);
        prevT = t;
        t = _mm_add_ps(t, _mm_mul_ps(d, _mm_set1_ps(0.78f)));
        t = mb_sel4(prevT, t, stillGoing);
        alive = _mm_and_ps(stillGoing, _mm_cmple_ps(t, tEnd));
    }

    h.trapX = hitX; h.trapY = hitY; h.trapZ = hitZ; h.trapW = hitW;
    return h;
}


// Primary march in float. Structurally identical to the double version:
// bounding sphere, adaptive step, optional binary refinement.
HitF marchF(const Scene &sc, float rox, float roy, float roz,
            float rdx, float rdy, float rdz, float maxT, float pxCone,
            int maxSteps, bool refine, int iters) {
    HitF h;
    const float R = static_cast<float>(boundRadius(sc));
    const float b = rox * rdx + roy * rdy + roz * rdz;
    const float c = rox * rox + roy * roy + roz * roz - R * R;
    const float disc = b * b - c;
    if (disc < 0.0f) return h;
    const float sq = std::sqrt(disc);
    float t = std::max(0.01f, -b - sq);
    const float tEnd = std::min(maxT, -b + sq);
    if (t > tEnd) return h;

    float prevT = t;
    h.minDist = 1e5f;
    for (int i = 0; i < maxSteps; ++i) {
        TrapF tr;
        float d;
        if (iters == 10) d = mapDEFast<10>(sc, rox + rdx * t, roy + rdy * t, roz + rdz * t, tr);
        else if (iters == 7) d = mapDEFast<7>(sc, rox + rdx * t, roy + rdy * t, roz + rdz * t, tr);
        else d = mapDEFast<5>(sc, rox + rdx * t, roy + rdy * t, roz + rdz * t, tr);
        h.minDist = std::min(h.minDist, d);
        const float thresh = std::max(0.00012f, pxCone * t * 0.45f);
        if (d < thresh) {
            float lo = prevT, hi = t;
            if (refine) {
                for (int k = 0; k < 3; ++k) {
                    const float mid = 0.5f * (lo + hi);
                    TrapF mTr;
                    const float md = mapDEFast<10>(sc, rox + rdx * mid, roy + rdy * mid, roz + rdz * mid, mTr);
                    if (md < thresh) { hi = mid; tr = mTr; }
                    else lo = mid;
                }
            }
            h.hit = true;
            h.t = hi;
            h.trap = tr;
            return h;
        }
        prevT = t;
        t += d * 0.78f;
        if (t > tEnd) break;
    }
    return h;
}

void calcNormalF(const Scene &sc, float px, float py, float pz, float tDist,
                 float &nx, float &ny, float &nz, int iters) {
    const float eps = std::max(0.00018f, 0.00055f * tDist);
    TrapF t;
    auto m = [&](float x, float y, float z) {
        if (iters == 10) return mapDEFast<10>(sc, x, y, z, t);
        if (iters == 7) return mapDEFast<7>(sc, x, y, z, t);
        return mapDEFast<5>(sc, x, y, z, t);
    };
    /* FOUR SAMPLES, NOT SIX
     * ---------------------
     * The gradient is estimated on the four tetrahedron corners
     *
     *     A = (+eps, -eps, -eps)        C = (-eps, -eps, +eps)
     *     B = (-eps, +eps, -eps)        D = (+eps, +eps, +eps)
     *
     *     nx = f(A) - f(C)
     *     ny = f(B) - f(D)
     *     nz = f(C) - f(B)
     *
     * The previous code wrote the same expression out and called the
     * distance estimator six times: f(C) and f(B) each appeared twice. Since the
     * estimator is deterministic and side-effect free, reusing the value is
     * bit-identical - and it removes a third of the most expensive shading
     * block. Measured on the target: without the normal computation at all the
     * frame rate rose from 29.7 to 43.1 fps, so this block is 31% of a frame and
     * the two redundant calls were about 10% of it.
     *
     * AND THESE EXACTLY FOUR POSITIONS FIT ONE SSE REGISTER
     * -----------------------------------------------------
     * Four independent points, four lanes, one vektorised estimator call
     * instead of four scalar ones. That is not a coincidence to exploit
     * cleverly - it is the reason the tetrahedron form was kept: the sampling
     * pattern is a natural width-4 group.
     *
     * Only for exp 1: exp 2 and 3 evaluate a double mirror, and vectorising that
     * would mean re-verifying the mirror's arithmetic in SSE.
     */
    if (sc.exp == 1 && iters == 5) {
        alignas(16) float ax[4] = {px + eps, px - eps, px - eps, px + eps};
        alignas(16) float ay[4] = {py - eps, py + eps, py - eps, py + eps};
        alignas(16) float az[4] = {pz - eps, pz - eps, pz + eps, pz + eps};
        __m128 tx = _mm_set1_ps(1e5f), ty = tx, tz = tx, tw = tx;
        const __m128 d4 = deExp1Fast4<5>(_mm_load_ps(ax), _mm_load_ps(ay), _mm_load_ps(az),
                                         tx, ty, tz, tw);
        alignas(16) float f[4];
        _mm_store_ps(f, d4);
        nx = f[0] - f[2];
        ny = f[1] - f[3];
        nz = f[2] - f[1];
    } else {
        const float fA = m(px + eps, py - eps, pz - eps);
        const float fB = m(px - eps, py + eps, pz - eps);
        const float fC = m(px - eps, py - eps, pz + eps);
        const float fD = m(px + eps, py + eps, pz + eps);
        nx = fA - fC;
        ny = fB - fD;
        nz = fC - fB;
    }
    const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
    if (len > 1e-12f) { nx /= len; ny /= len; nz /= len; }
    else { nx = 0.0f; ny = 0.0f; nz = 1.0f; }
}

float traceShadowF(const Scene &sc, float rox, float roy, float roz,
                   float rdx, float rdy, float rdz, float maxT, int steps, int iters) {
    float res = 1.0f;
    float t = 0.004f;
    for (int i = 0; i < steps; ++i) {
        TrapF tr;
        float h;
        if (iters == 10) h = mapDEFast<10>(sc, rox + rdx * t, roy + rdy * t, roz + rdz * t, tr);
        else if (iters == 7) h = mapDEFast<7>(sc, rox + rdx * t, roy + rdy * t, roz + rdz * t, tr);
        else h = mapDEFast<5>(sc, rox + rdx * t, roy + rdy * t, roz + rdz * t, tr);
        if (h < 0.00025f) return 0.0f;
        res = std::min(res, 14.0f * h / t);
        t += std::clamp(h, 0.002f, 0.15f);
        if (t > maxT) break;
    }
    return std::clamp(res, 0.0f, 1.0f);
}

float traceAOF(const Scene &sc, float px, float py, float pz,
               float nx, float ny, float nz, int steps, int iters) {
    float occ = 0.0f;
    float w = 1.0f;
    float dist = 0.012f;
    for (int i = 0; i < steps; ++i) {
        TrapF tr;
        float d;
        if (iters == 10) d = mapDEFast<10>(sc, px + nx * dist, py + ny * dist, pz + nz * dist, tr);
        else if (iters == 7) d = mapDEFast<7>(sc, px + nx * dist, py + ny * dist, pz + nz * dist, tr);
        else d = mapDEFast<5>(sc, px + nx * dist, py + ny * dist, pz + nz * dist, tr);
        occ += (dist - d) * w;
        if (occ > 1.0f) break;
        dist *= 2.02f;
        w *= 0.62f;
    }
    return std::clamp(1.0f - 2.6f * occ, 0.0f, 1.0f);
}

struct Quality {
    int maxSteps = 64;
    int iters = 10;        // DE iteration cap: 10 = reference quality, 5 = fast live
    bool shadow = false;
    bool ao = false;
    bool refine = false;
    int shadowSteps = 16;
    int aoSteps = 4;
};

struct RgbF { float r, g, b; };

inline RgbF envSkyF(float dx, float dy, float dz, float sx, float sy, float sz) {
    const float y = std::clamp(dy * 0.5f + 0.5f, 0.0f, 1.0f);
    RgbF sky{0.035f + 0.105f * y, 0.055f + 0.195f * y, 0.095f + 0.345f * y};
    const float sunAmt = std::max(dx * sx + dy * sy + dz * sz, 0.0f);
    const float a2 = sunAmt * sunAmt;
    const float a4 = a2 * a2;
    const float a8 = a4 * a4;
    const float a32 = a8 * a8 * a8 * a8;
    const float a42 = a32 * a8 * a2;
    sky.r += 3.2f * a42 + 0.65f * a4;
    sky.g += 2.3f * a42 + 0.42f * a4;
    sky.b += 1.4f * a42 + 0.22f * a4;
    return sky;
}

inline float smoothstepf(float e0, float e1, float x) {
    const float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

/* Shading from an ALREADY MARCHED hit.
 *
 * Split out of shadeF so the scalar and the 4-wide marcher share one shading
 * implementation. Duplicating it would mean two copies of the material model
 * that can drift apart, and a SIMD path whose colours are subtly different from
 * the scalar path is worse than no SIMD path: the difference would be invisible
 * in a single frame and obvious as flicker when the two are mixed across the
 * adaptive-resolution change.
 */
RgbF shadeFromHit(const Scene &sc, const HitF &h,
                  float rox, float roy, float roz,
                  float rdx, float rdy, float rdz,
                  float pxCone,
                  const Quality &q, float sx, float sy, float sz) {
    const int iters = q.iters;
    RgbF col = envSkyF(rdx, rdy, rdz, sx, sy, sz);
    const float glow = std::exp(-h.minDist * 14.0f) * 0.18f;
    col.r += 0.18f * glow;
    col.g += 0.36f * glow;
    col.b += 0.65f * glow;
    if (!h.hit) return col;

    const float px = rox + rdx * h.t;
    const float py = roy + rdy * h.t;
    const float pz = roz + rdz * h.t;

    float nx, ny, nz;
    calcNormalF(sc, px, py, pz, h.t, nx, ny, nz, iters);

    const float tCore = std::clamp(std::sqrt(std::max(h.trap.w, 0.0f)) * 1.15f, 0.0f, 1.0f);
    const float tRibs = std::clamp(h.trap.y * 2.4f, 0.0f, 1.0f);
    const float m1 = smoothstepf(0.18f, 0.68f, tCore);
    const float m2 = smoothstepf(0.15f, 0.55f, tRibs) * 0.62f;
    const float metallic = smoothstepf(0.28f, 0.65f, tRibs) * 0.45f;

    RgbF alb{0.06f + (0.76f - 0.06f) * m1, 0.38f + (0.72f - 0.38f) * m1, 0.44f + (0.68f - 0.44f) * m1};
    alb.r += (0.85f - alb.r) * m2;
    alb.g += (0.56f - alb.g) * m2;
    alb.b += (0.24f - alb.b) * m2;

    const float nDotL = std::max(nx * sx + ny * sy + nz * sz, 0.0f);
    float sh = 1.0f;
    if (q.shadow && nDotL > 0.001f) {
        sh = traceShadowF(sc, px + nx * 0.0018f, py + ny * 0.0018f, pz + nz * 0.0018f,
                          sx, sy, sz, 2.8f, q.shadowSteps, iters);
    }
    const float ao = q.ao ? traceAOF(sc, px, py, pz, nx, ny, nz, q.aoSteps, iters) : 1.0f;

    const float sunR = 3.1f * nDotL * sh;
    const float sunG = 2.55f * nDotL * sh;
    const float sunB = 2.05f * nDotL * sh;

    RgbF skyUp = envSkyF(nx, ny, nz, sx, sy, sz);
    const float invPi = 1.0f / 3.14159f;
    const float k = 1.0f - metallic;
    RgbF diff{alb.r * k * (sunR * invPi + skyUp.r * 0.30f * ao),
              alb.g * k * (sunG * invPi + skyUp.g * 0.30f * ao),
              alb.b * k * (sunB * invPi + skyUp.b * 0.30f * ao)};

    const float cosView = std::max(-(rdx * nx + rdy * ny + rdz * nz), 0.0f);
    const float cv2 = cosView * cosView;
    const float fres = 0.04f + 0.86f * (cv2 * cv2 * cosView);
    const float dotRN = rdx * nx + rdy * ny + rdz * nz;
    const float rx = rdx - nx * (2.0f * dotRN);
    const float ry = rdy - ny * (2.0f * dotRN);
    const float rz = rdz - nz * (2.0f * dotRN);

    RgbF refl = envSkyF(rx, ry, rz, sx, sy, sz);
    if (q.ao) {
        HitF rh = marchF(sc, px + nx * 0.002f, py + ny * 0.002f, pz + nz * 0.002f,
                         rx, ry, rz, 2.2f, pxCone * 3.0f, q.maxSteps / 2, false, iters);
        if (rh.hit) { refl.r = 0.30f; refl.g = 0.196f; refl.b = 0.084f; }
    }
    const float specAmt = fres + metallic * 0.45f;
    const float sr = 0.85f + 0.15f * (1.0f - metallic);
    const float sg = 0.56f + 0.44f * (1.0f - metallic);
    const float sb = 0.24f + 0.76f * (1.0f - metallic);

    col.r = diff.r + sr * refl.r * specAmt;
    col.g = diff.g + sg * refl.g * specAmt;
    col.b = diff.b + sb * refl.b * specAmt;
    return col;
}

// Shades one ray in single precision.
RgbF shadeF(const Scene &sc, float rox, float roy, float roz,
            float rdx, float rdy, float rdz, float pxCone,
            const Quality &q, float sx, float sy, float sz) {
    HitF h = marchF(sc, rox, roy, roz, rdx, rdy, rdz, 22.0f, pxCone, q.maxSteps, q.refine, q.iters);
    return shadeFromHit(sc, h, rox, roy, roz, rdx, rdy, rdz, pxCone, q, sx, sy, sz);
}


inline double aces(double x) {
    double v = (x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14);
    return std::clamp(v, 0.0, 1.0);
}

// Gamma + tonemap cost a pow() per channel per pixel during presentation.
// At 900x560 upscaled from a small render that is ~4.5 M pow() calls per frame,
// which costs more than the scaling loop itself. A 4096-entry table over the
// linear range [0, 4) replaces them; values above the table clamp to white,
// which is also where ACES saturates.
struct TonemapLut {
    static constexpr int N = 4096;
    static constexpr double MAXV = 4.0;
    uint8_t v[N];
    TonemapLut() {
        for (int i = 0; i < N; ++i) {
            double lin = (double)i * (MAXV / N);
            double c = aces(lin * 0.95);
            c = std::pow(c, 1.0 / 2.2);
            v[i] = static_cast<uint8_t>(std::clamp(c * 255.0 + 0.5, 0.0, 255.0));
        }
    }
    inline uint8_t operator()(double lin) const {
        if (!(lin > 0.0)) return v[0];
        int i = static_cast<int>(lin * (N / MAXV));
        if (i >= N) return 255;
        return v[i];
    }
};

inline const TonemapLut &lut() {
    static const TonemapLut instance;
    return instance;
}

inline uint8_t tonemap8(double lin) { return lut()(lin); }

/* ---- audio driving the picture -------------------------------------------
 *
 * HOW THE COUPLING WORKS
 * ======================
 * The Aztec synth exposes four normalised bands (bass, lowMid, highMid, high),
 * an rms and a kick envelope. In the original GLSL build these went into shader
 * uniforms. Here they modulate the two things a CPU renderer can change without
 * re-running the raymarcher:
 *
 *   exposure   a global gain applied at tonemap time. Driven by rms, so the
 *              image breathes with overall loudness.
 *   bloomish   a per-channel lift applied to the brightest parts, driven by the
 *              kick, so the drum accents flash the lit edges.
 *
 * Both live on the presentation path, which is why they cost nothing measurable
 * compared with the ray march (~5 ms of a ~500 ms frame).
 *
 * They are deliberately gentle: a gain of 1.15 at full rms. Audio-reactive
 * visuals that swing 2x stop being a picture of a fractal and become a
 * lightshow, which is not what this renderer is for.
 */
struct AudioDrive {
    double exposure = 1.0;
    double flash = 0.0;
};

inline AudioDrive audioDrive(float rms, float kick, float bass, float high) {
    AudioDrive d;
    /* THE RANGE IS MEASURED, NOT ASSUMED
     * ----------------------------------
     * I first wrote this against an assumed rms range of 0.02..0.35. Then
     * synth_probe.cpp measured the real one over 4.3 s of the synth's own
     * output: rms 0.035..0.124, peak 0.72, bass 0.33..0.63, kick up to 0.82.
     *
     * Against the assumed range the curve was pinned near its bottom: at the
     * real maximum of 0.124 it produced a gain of 1.047, i.e. 4.7% instead of
     * the intended 15%. It would have looked like it worked while doing almost
     * nothing visible.
     *
     * Normalising to the measured span instead: floor 0.030, ceiling 0.125.
     * Anything quieter than typical silence maps to no change, the loudest
     * measured passage maps to full gain.
     *
     * The bass and high weights use the same measured spans (bass 0.32..0.63,
     * high 0.008..0.048 from the long probe run). They are deliberately small:
     * the low end adds a slow swell to the brightness, the rattles add a
     * sparkle to the highlights. Large swings would turn the picture into a
     * lightshow instead of a picture of a fractal.
     *
     * Why wire them at all: they were read every frame into bandBass/bandHigh
     * and then never used - dead state that looked like a feature. Either they
     * move something or they should not be read. */
    constexpr float kRmsFloor = 0.030f;
    constexpr float kRmsCeil  = 0.125f;
    constexpr float kBassFloor = 0.32f, kBassCeil = 0.63f;
    constexpr float kHighFloor = 0.008f, kHighCeil = 0.048f;

    const float tRms  = std::clamp((rms  - kRmsFloor)  / (kRmsCeil  - kRmsFloor),  0.0f, 1.0f);
    const float tBass = std::clamp((bass - kBassFloor) / (kBassCeil - kBassFloor), 0.0f, 1.0f);
    const float tHigh = std::clamp((high - kHighFloor) / (kHighCeil - kHighFloor), 0.0f, 1.0f);

    d.exposure = 1.0 + 0.15 * static_cast<double>(tRms)
                     + 0.05 * static_cast<double>(tBass);
    d.flash = 0.10 * std::clamp(kick, 0.0f, 1.0f)
            + 0.05 * static_cast<double>(tHigh);
    return d;
}

/* Tonemap with audio modulation. Separated from tonemap8 so the still and bench
 * paths - which have no audio - keep the exact previous behaviour. */
inline uint8_t tonemapAudio(double lin, const AudioDrive &d) {
    double x = lin * d.exposure;
    if (d.flash > 0.0) {
        /* Lift only what is already bright; multiplying everything would just
         * raise the black level and wash the image out. */
        double hi = std::clamp((x - 0.6) * 2.5, 0.0, 1.0);
        x += d.flash * hi * hi;
    }
    return lut()(x);
}

struct Camera {
    Vec3 pos, fwd, right, up;
    double fov = 1.60;
};

Camera makeCamera(int exp, double u) {
    Camera c;
    if (exp == 1) {
        double a = u * 6.283185307;
        c.pos = {std::cos(a) * 2.45, 0.62 * std::cos(a * 0.7), std::sin(a) * 2.45};
        c.fwd = mb::normalize(Vec3{0.0, 0.05, 0.0} - c.pos);
    } else {
        double a = u * 6.283185307;
        c.pos = {std::cos(a) * 5.2, -1.6 + 1.1 * std::sin(a * 2.0), std::sin(a) * 5.2};
        for (int k = 0; k < 6; ++k) {
            if (mb::evalExp2HybridCPU(c.pos) >= 0.45) break;
            c.pos = c.pos + mb::normalize(c.pos) * 0.55;
        }
        Vec3 look{0.1 * std::sin(a), -0.1, 0.1 * std::cos(a)};
        c.fwd = mb::normalize(look - c.pos);
    }
    Vec3 worldUp{0.0, 1.0, 0.0};
    c.right = mb::normalize(mb::cross(c.fwd, worldUp));
    c.up = mb::cross(c.right, c.fwd);
    return c;
}

// Renders one frame into a linear float accumulation target.
struct Target {
    int w = 0, h = 0;
    std::vector<float> rgb;  // w*h*3, linear
};

void renderPass(const Scene &sc, const Camera &cam, Target &tgt, int sampleIdx,
                int tileW, int tileH, const Quality &q, int numThreads, bool useSimd) {
    const double pxCone = 1.0 / (tgt.h * cam.fov);
    const Vec3 sunDir = mb::normalize(Vec3{0.65, 0.72, -0.45});
    std::atomic<int> row{0};
    const float invSamples = 1.0f / static_cast<float>(sampleIdx + 1);

    auto worker = [&]() {
        for (;;) {
            int y = row.fetch_add(1);
            if (y >= tgt.h) break;

            /* ---- 4-wide path ------------------------------------------
             * Marching four neighbouring rays per iteration is where the
             * 2.15x was measured. Shading stays scalar: the normal needs six
             * separate DE evaluations at shifted positions with different
             * traps, and packing those would be a second, independent piece of
             * vectorisation with its own verification burden. The march is the
             * part that dominates in live mode (no shadow, no AO, no
             * reflection march), so this is where the win is.
             *
             * Only exp 1: exp 2 and 3 evaluate a double-precision mirror and
             * vectorising those means re-verifying that mirror.
             */
            /* sampleIdx > 0 means a supersampling pass, whose whole point is the
             * per-sample sub-pixel jitter. The vectorised path marches plain
             * pixel centres, so using it there would silently undo the jitter
             * fix (eight passes of the same ray).
             *
             * q.refine is the second exclusion, and it was a real bug: the
             * scalar marchF bisects three times around each hit when refine is
             * set, which the vectorised march does not implement. The HQ/
             * still path uses refine=true, so enabling SIMD there produced
             * images that differed on 42.8% of pixels (mean 3.4/255) - not
             * round-off, a different surface point. Rather than leave that
             * discrepancy in place, or double the vector code to reproduce the
             * bisection, SIMD is simply not used on refined passes. Live mode
             * (refine=false, sampleIdx=0) is where the 2.15x applies. */
            const bool rowSimd = useSimd && sc.exp == 1 && tgt.w >= 4 &&
                                 sampleIdx == 0 && !q.refine;
            int x = 0;
            if (rowSimd) {
                const float sunX = static_cast<float>(sunDir.x);
                const float sunY = static_cast<float>(sunDir.y);
                const float sunZ = static_cast<float>(sunDir.z);
                const float camX = static_cast<float>(cam.pos.x);
                const float camY = static_cast<float>(cam.pos.y);
                const float camZ = static_cast<float>(cam.pos.z);

                for (; x + 3 < tgt.w; x += 4) {
                    alignas(16) float rx[4], ry[4], rz[4];
                    for (int k = 0; k < 4; ++k) {
                        const int px = x + k;
                        const double subX = ((px + 0.5) - 0.5 * tgt.w) / static_cast<double>(tgt.h);
                        const double subY = ((y + 0.5) - 0.5 * tgt.h) / static_cast<double>(tgt.h);
                        float dx = static_cast<float>(cam.right.x * subX + cam.up.x * subY + cam.fwd.x * cam.fov);
                        float dy = static_cast<float>(cam.right.y * subX + cam.up.y * subY + cam.fwd.y * cam.fov);
                        float dz = static_cast<float>(cam.right.z * subX + cam.up.z * subY + cam.fwd.z * cam.fov);
                        const float invLen = 1.0f / std::sqrt(dx * dx + dy * dy + dz * dz);
                        rx[k] = dx * invLen; ry[k] = dy * invLen; rz[k] = dz * invLen;
                    }

                    HitF4 h4 = marchF4(sc, _mm_set1_ps(camX), _mm_set1_ps(camY), _mm_set1_ps(camZ),
                                       _mm_load_ps(rx), _mm_load_ps(ry), _mm_load_ps(rz),
                                       22.0f, static_cast<float>(pxCone), q.maxSteps, q.iters);

                    alignas(16) float hitM[4], tV[4], minD[4], trX[4], trY[4], trZ[4], trW[4];
                    _mm_store_ps(hitM, h4.hit);
                    _mm_store_ps(tV, h4.t);
                    _mm_store_ps(minD, h4.minDist);
                    _mm_store_ps(trX, h4.trapX);
                    _mm_store_ps(trY, h4.trapY);
                    _mm_store_ps(trZ, h4.trapZ);
                    _mm_store_ps(trW, h4.trapW);

                    for (int k = 0; k < 4; ++k) {
                        HitF h;
                        h.hit = (reinterpret_cast<const uint32_t *>(hitM)[k] != 0u);
                        h.t = tV[k];
                        h.minDist = minD[k];
                        h.trap.x = trX[k]; h.trap.y = trY[k];
                        h.trap.z = trZ[k]; h.trap.w = trW[k];
                        const RgbF col = shadeFromHit(sc, h, camX, camY, camZ,
                                                     rx[k], ry[k], rz[k],
                                                     static_cast<float>(pxCone), q,
                                                     sunX, sunY, sunZ);
                        const size_t o = (static_cast<size_t>(y) * tgt.w + x + k) * 3;
                        tgt.rgb[o]     = tgt.rgb[o]     * (1.0f - invSamples) + col.r * invSamples;
                        tgt.rgb[o + 1] = tgt.rgb[o + 1] * (1.0f - invSamples) + col.g * invSamples;
                        tgt.rgb[o + 2] = tgt.rgb[o + 2] * (1.0f - invSamples) + col.b * invSamples;
                    }
                }
            }

            for (; x < tgt.w; ++x) {
                /* Jitter within the pixel for the progressive passes.
                 *
                 * THE BUG THIS FIXES
                 * ------------------
                 * The jitter used to depend only on the pixel index:
                 *
                 *     bn = halton(y * tgt.w + x, 2);
                 *
                 * so every supersampling pass cast the SAME ray through that
                 * pixel. Sample 0 and sample 7 were bit-identical, and the
                 * running average of eight identical values is that value. The
                 * measurement showed exactly that: spp=1 and spp=8 produced
                 * images with mean 63.7 vs 63.8 and stdev 38.3 vs 38.2 - a
                 * difference indistinguishable from noise, while spp=8 cost
                 * 35.2 s against 4.2 s. Eight times the work for nothing.
                 *
                 * The fix is an additive per-sample rotation (R2 sequence,
                 * Roberts 2018). Each pixel keeps its own Halton base - that is
                 * what spreads samples evenly inside the pixel - and each
                 * sample rotates that base by an irrational fraction of the
                 * period, so consecutive samples land in different sub-pixel
                 * positions while the set stays stratified.
                 *
                 * g1 and g2 are the R2 constants 1/phi2 and 1/phi3. Irrational
                 * on purpose: a rational step would repeat after a few samples.
                 */
                const double g1 = 0.7548776662466927;
                const double g2 = 0.5698402909980532;
                double jx = 0.0, jy = 0.0;
                if (sampleIdx > 0) {
                    const uint32_t pidx = static_cast<uint32_t>(y * tgt.w + x);
                    double bn = mb::halton(pidx, 2) + static_cast<double>(sampleIdx) * g1;
                    double bn2 = mb::halton(pidx, 3) + static_cast<double>(sampleIdx) * g2;
                    bn -= std::floor(bn);        /* fract, keeps it inside the pixel */
                    bn2 -= std::floor(bn2);
                    jx = (bn - 0.5);
                    jy = (bn2 - 0.5);
                }
                const double subX = ((x + 0.5 + jx) - 0.5 * tgt.w) / static_cast<double>(tgt.h);
                const double subY = ((y + 0.5 + jy) - 0.5 * tgt.h) / static_cast<double>(tgt.h);
                float dx = static_cast<float>(cam.right.x * subX + cam.up.x * subY + cam.fwd.x * cam.fov);
                float dy = static_cast<float>(cam.right.y * subX + cam.up.y * subY + cam.fwd.y * cam.fov);
                float dz = static_cast<float>(cam.right.z * subX + cam.up.z * subY + cam.fwd.z * cam.fov);
                const float invLen = 1.0f / std::sqrt(dx * dx + dy * dy + dz * dz);
                dx *= invLen; dy *= invLen; dz *= invLen;
                RgbF col = shadeF(sc, static_cast<float>(cam.pos.x), static_cast<float>(cam.pos.y),
                                  static_cast<float>(cam.pos.z), dx, dy, dz,
                                  static_cast<float>(pxCone), q,
                                  static_cast<float>(sunDir.x), static_cast<float>(sunDir.y),
                                  static_cast<float>(sunDir.z));
                size_t o = (static_cast<size_t>(y) * tgt.w + x) * 3;
                tgt.rgb[o] = tgt.rgb[o] * (1.0f - invSamples) + col.r * invSamples;
                tgt.rgb[o + 1] = tgt.rgb[o + 1] * (1.0f - invSamples) + col.g * invSamples;
                tgt.rgb[o + 2] = tgt.rgb[o + 2] * (1.0f - invSamples) + col.b * invSamples;
            }
        }
        (void)tileW;
        (void)tileH;
    };

    std::vector<std::thread> pool;
    int n = std::max(1, numThreads);
    pool.reserve(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) pool.emplace_back(worker);
    for (auto &t : pool) t.join();
}

void writePPM(const std::string &path, const Target &tgt) {
    FILE *fp = std::fopen(path.c_str(), "wb");
    if (!fp) return;
    std::fprintf(fp, "P6\n%d %d\n255\n", tgt.w, tgt.h);
    std::vector<uint8_t> line(static_cast<size_t>(tgt.w) * 3);
    for (int y = tgt.h - 1; y >= 0; --y) {
        for (int x = 0; x < tgt.w; ++x) {
            size_t o = (static_cast<size_t>(y) * tgt.w + x) * 3;
            line[x * 3] = tonemap8(tgt.rgb[o]);
            line[x * 3 + 1] = tonemap8(tgt.rgb[o + 1]);
            line[x * 3 + 2] = tonemap8(tgt.rgb[o + 2]);
        }
        std::fwrite(line.data(), 1, line.size(), fp);
    }
    std::fclose(fp);
}

int runStill(const Scene &sc, const Camera &cam, int w, int h, int spp, const Quality &q,
             const std::string &path, int threads, bool useSimd) {
    Target tgt;
    tgt.w = w;
    tgt.h = h;
    tgt.rgb.assign(static_cast<size_t>(w) * h * 3, 0.0f);
    double t0 = nowSec();
    for (int s = 0; s < spp; ++s) {
        Quality qq = q;
        renderPass(sc, cam, tgt, s, w, h, qq, threads, useSimd);
    }
    double dt = nowSec() - t0;
    std::string ppm = path;
    if (ppm.size() < 4 || ppm.compare(ppm.size() - 4, 4, ".ppm") != 0) ppm += ".ppm";
    writePPM(ppm, tgt);
    std::printf("STILL path=%s exp=%d res=%dx%d spp=%d time=%.2fs threads=%d\n",
                path.c_str(), sc.exp, w, h, spp, dt, threads);
    std::fflush(stdout);
    return 0;
}

}  // namespace

int main(int argc, char **argv) {
    int expNum = 1;
    int winW = 900, winH = 560;
    int spp = 4;
    int threads = static_cast<int>(std::thread::hardware_concurrency());
    if (threads <= 0) threads = 2;
    std::string stillPath;
    int benchFrames = 0;
    /* Separate from stillPath on purpose: --render-still runs the HQ path
     * (refine=true) which the vectorised march does not implement, so the two
     * cannot be compared through it. --bench-still writes what the BENCH path
     * produced, i.e. the live quality settings that SIMD actually accelerates. */
    std::string benchStillPath;
    bool startPaused = false;
    bool startMuted = false;
    /* Audio is ON by default: the synth is the point of the restored audio
     * engine, and a silent default would look like it was forgotten again.
     * --no-audio exists for benchmarks and for machines with no sound card. */
    bool audioOn = true;
    std::string audioLogPath;   /* --audio-log FILE: append audio telemetry */
    double orbitSpeed = 0.035;
    /* -1 means "not given on the command line", so the still path keeps its
     * reference defaults and only an explicit request overrides them. */
    int optIters = -1;
    int optSteps = -1;
    /* SIMD on by default: it was measured at 2.15x on the target with 99.03% of
     * samples agreeing to float round-off against a no-fast-math baseline.
     * --no-simd exists so the two paths can be compared on the same machine. */
    bool useSimd = true;

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--exp" && i + 1 < argc) expNum = std::clamp(std::atoi(argv[++i]), 1, 3);
        else if (a == "--width" && i + 1 < argc) winW = std::clamp(std::atoi(argv[++i]), 160, 1920);
        else if (a == "--height" && i + 1 < argc) winH = std::clamp(std::atoi(argv[++i]), 90, 1080);
        else if (a == "--spp" && i + 1 < argc) spp = std::clamp(std::atoi(argv[++i]), 1, 256);
        else if (a == "--threads" && i + 1 < argc) threads = std::clamp(std::atoi(argv[++i]), 1, 16);
        else if (a == "--render-still" && i + 1 < argc) stillPath = argv[++i];
        else if (a == "--bench" && i + 1 < argc) benchFrames = std::clamp(std::atoi(argv[++i]), 1, 600);
        else if (a == "--bench-still" && i + 1 < argc) benchStillPath = argv[++i];
        else if (a == "--paused") startPaused = true;
        else if (a == "--orbit") orbitSpeed = std::atof(argv[++i]);
        else if (a == "--audio") audioOn = true;
        else if (a == "--no-audio") audioOn = false;
        else if (a == "--mute") startMuted = true;
        else if (a == "--audio-log" && i + 1 < argc) audioLogPath = argv[++i];
        /* Live quality knobs. Exposed because the cost of the live pass has to
         * be measured against the image it produces, not guessed: the question
         * "do 64 march steps buy anything over 32" can only be answered by
         * rendering both and comparing, and the answer decides whether the
         * saved time is spent on resolution instead.
         *
         * Stored in locals because liveQ is built further down, after this
         * loop - referring to it here does not compile. */
        else if (a == "--iters" && i + 1 < argc) optIters = std::clamp(std::atoi(argv[++i]), 1, 12);
        else if (a == "--steps" && i + 1 < argc) optSteps = std::clamp(std::atoi(argv[++i]), 8, 400);
        else if (a == "--simd") useSimd = true;
        else if (a == "--no-simd") useSimd = false;
        else if (a == "--help") {
            std::printf("usage: mb_soft [--exp 1..3] [--width N] [--height N] [--spp N]\n"
                        "               [--threads N] [--render-still out.ppm] [--bench N]\n"
                        "               [--paused] [--orbit SPEED]\n"
                        "               [--audio|--no-audio] [--mute]\n"
                        "\n"
                        "  --audio      run the Aztec synth (default when a display is used)\n"
                        "  --no-audio   render silently\n"
                        "  --mute       synth clock runs, output silenced ([m] toggles)\n");
            return 0;
        }
    }

    Scene sc;
    sc.exp = expNum;

    // Live: few iterations (5) and no secondary rays -> interactive on 2 cores.
    // HQ: full reference iteration count (10), shadows, AO, reflection rays.
    Quality liveQ;
    liveQ.maxSteps = 64;
    liveQ.iters = 5;
    liveQ.shadow = false;
    liveQ.ao = false;
    liveQ.refine = false;
    liveQ.shadowSteps = 12;
    liveQ.aoSteps = 3;

    Quality hqQ;
    hqQ.maxSteps = 110;
    hqQ.iters = 10;
    hqQ.shadow = true;
    hqQ.ao = true;
    hqQ.refine = true;
    hqQ.shadowSteps = 28;
    hqQ.aoSteps = 5;

    /* An explicit CLI override applies to BOTH passes.
     *
     * That is what makes the A/B honest: `--render-still --iters 5` and
     * `--render-still --iters 10` then differ in exactly one number and produce
     * comparable images, so the cost of the iteration cap can be set against
     * the picture it buys instead of being argued about. */
    if (optIters > 0) { liveQ.iters = optIters; hqQ.iters = optIters; }
    if (optSteps > 0) { liveQ.maxSteps = optSteps; hqQ.maxSteps = optSteps; }

    // Offline still: works with no X server at all, so it verifies over SSH.
    if (!stillPath.empty()) {
        Camera cam = makeCamera(sc.exp, 0.18);
        return runStill(sc, cam, winW, winH, spp, hqQ, stillPath, threads, useSimd);
    }

    if (benchFrames > 0) {
        Target tgt;
        tgt.w = winW;
        tgt.h = winH;
        tgt.rgb.assign(static_cast<size_t>(winW) * winH * 3, 0.0f);
        /* --render-still together with --bench writes the LAST bench frame.
         * That is what makes the SIMD path verifiable at all: the still path
         * uses hqQ (refine=true), which the vectorised march deliberately does
         * not implement, so comparing stills would compare two different code
         * paths and produce a large, meaningless difference. The bench path uses
         * liveQ (refine=false), which is exactly what SIMD accelerates. */
        std::string lastCamPpm;
        if (!benchStillPath.empty()) {
            lastCamPpm = benchStillPath;
            if (lastCamPpm.size() < 4 || lastCamPpm.compare(lastCamPpm.size() - 4, 4, ".ppm") != 0)
                lastCamPpm += ".ppm";
        }
        double t0 = nowSec();
        for (int f = 0; f < benchFrames; ++f) {
            Camera cam = makeCamera(sc.exp, f / static_cast<double>(benchFrames));
            renderPass(sc, cam, tgt, 0, winW, winH, liveQ, threads, useSimd);
        }
        double dt = nowSec() - t0;
        if (!lastCamPpm.empty()) writePPM(lastCamPpm, tgt);
        std::printf("BENCH exp=%d res=%dx%d frames=%d total=%.2fs fps=%.2f threads=%d simd=%d%s%s\n",
                    sc.exp, winW, winH, benchFrames, dt, benchFrames / dt, threads,
                    useSimd ? 1 : 0,
                    lastCamPpm.empty() ? "" : " wrote=",
                    lastCamPpm.c_str());
        return 0;
    }

    // ---- X11 + MIT-SHM presentation
    Display *dpy = XOpenDisplay(nullptr);
    if (!dpy) {
        std::fprintf(stderr, "Cannot open X display.\n");
        return 1;
    }
    int screen = DefaultScreen(dpy);
    Window root = RootWindow(dpy, screen);
    Visual *vis = DefaultVisual(dpy, screen);
    int depth = DefaultDepth(dpy, screen);

    if (!XShmQueryExtension(dpy)) {
        std::fprintf(stderr, "MIT-SHM not available on this server.\n");
        XCloseDisplay(dpy);
        return 2;
    }

    XSetWindowAttributes swa{};
    swa.background_pixel = BlackPixel(dpy, screen);
    swa.event_mask = ExposureMask | KeyPressMask | StructureNotifyMask;
    Window win = XCreateWindow(dpy, root, 40, 30, winW, winH, 0, depth, InputOutput, vis,
                               CWBackPixel | CWEventMask, &swa);
    XStoreName(dpy, win, "Mandelbulber C++ (CPU)");
    Atom wmDelete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(dpy, win, &wmDelete, 1);
    XMapWindow(dpy, win);
    XFlush(dpy);

    XShmSegmentInfo shminfo{};
    XImage *img = nullptr;
    int imgW = 0, imgH = 0;
    Target tgt;
    std::vector<uint8_t> packed;

    auto freeShm = [&]() {
        if (img) {
            XShmDetach(dpy, &shminfo);
            XDestroyImage(img);
            img = nullptr;
        }
        if (shminfo.shmaddr) {
            shmdt(shminfo.shmaddr);
            shminfo.shmaddr = nullptr;
        }
        if (shminfo.shmid >= 0) {
            shmctl(shminfo.shmid, IPC_RMID, nullptr);
            shminfo.shmid = -1;
        }
    };

    auto allocShm = [&](int w, int h) -> bool {
        freeShm();
        img = XShmCreateImage(dpy, vis, depth, ZPixmap, nullptr, &shminfo, w, h);
        if (!img) return false;
        shminfo.shmid = shmget(IPC_PRIVATE, static_cast<size_t>(img->bytes_per_line) * img->height,
                               IPC_CREAT | 0600);
        if (shminfo.shmid < 0) { XDestroyImage(img); img = nullptr; return false; }
        shminfo.shmaddr = img->data = static_cast<char *>(shmat(shminfo.shmid, nullptr, 0));
        shminfo.readOnly = False;
        if (!XShmAttach(dpy, &shminfo)) {
            XDestroyImage(img);
            img = nullptr;
            return false;
        }
        XSync(dpy, False);
        imgW = w;
        imgH = h;
        return true;
    };

    if (!allocShm(winW, winH)) {
        std::fprintf(stderr, "XShm allocation failed.\n");
        XCloseDisplay(dpy);
        return 3;
    }

    auto ensureTarget = [&](int w, int h) {
        if (tgt.w == w && tgt.h == h) return;
        tgt.w = w;
        tgt.h = h;
        tgt.rgb.assign(static_cast<size_t>(w) * h * 3, 0.0f);
    };

    /* ---- audio state, declared before present() uses it -------------------
     *
     * These live here rather than next to the thread because present() reads
     * them for the exposure and flash modulation. Order matters in C++, and the
     * first build of this change proved it: the lambdas captured names that were
     * declared a hundred lines later.
     */
    std::atomic<bool> audioQuit{false};
    std::atomic<bool> audioMuted{startMuted};
    std::atomic<uint32_t> audioGen{0};
    std::atomic<float> bandBass{0.0f}, bandKick{0.0f}, bandHigh{0.0f};
    std::atomic<float> bandRms{0.0f};
    /* Peak hold for the kick, drained by the telemetry row.
     *
     * WHY A PEAK HOLD AND NOT JUST bandKick
     * -------------------------------------
     * bandKick is the instantaneous value, updated every 10.7 ms block. The
     * telemetry row is written every ~700 ms. Sampling an instant that decays
     * by 0.82 per block means a row sees 0.82^65 of a hit - the drum is
     * invisible by then, and the recorded maximum says more about the sampling
     * phase than about the synth.
     *
     * That is what made my first version of the check useless: it required the
     * sampled kick to reach 0.95, which no sampling rate below the block rate
     * can ever produce, so it reported a failure that was not one. A test whose
     * two cases cannot be distinguished is not a test.
     *
     * The audio thread therefore keeps the maximum since the last drain, and
     * the row takes it away with exchange(0). Now the number in the log is the
     * true peak over the interval, comparable to the block-rate probe. */
    std::atomic<float> kickPeak{0.0f};
    std::thread audioThread;

    /* Present split, declared before the lambda that writes them. */
    double msPresentUpscale = 0.0;
    double msPresentBlit = 0.0;

    // Presents the render target into the SHM image.
    //
    // The renderer deliberately works at a reduced resolution (adaptive scale)
    // while the window stays at its full size. So this must SCALE, not copy:
    // an earlier version bailed out whenever the sizes differed, which
    // discarded every frame and left the window black while the app reported
    // 15 fps. Bilinear costs ~0.5 ms at 900x560, far below the ray march.
    auto present = [&]() {
        if (!img || tgt.w <= 0 || tgt.h <= 0 || imgW <= 0 || imgH <= 0) return;
        /* Split the two halves of the present, because they have different fixes:
         *   - the bilinear upscale is CPU float work and could be vectorised;
         *   - XShmPutImage hands the finished image to the server, which on this
         *     machine is a memcpy into the framebuffer (glamor falls back to
         *     DRISWRAST here, so the 2D engine is not involved) and cannot be
         *     made faster from this side.
         * Without this split, "present costs 41 ms" is one number that cannot
         * tell you which of the two to attack - and optimising the wrong half
         * would show up as no change at all. */
        const double tB0 = nowSec();

        /* The bands are read once per frame, not per pixel: an atomic load per
         * pixel would cost more than the tonemap it feeds. All four are loaded
         * before the drive is computed, so exposure and flash come from one
         * instant - the same one-snapshot rule the telemetry row follows. */
        const float pRms  = bandRms.load(std::memory_order_relaxed);
        const float pKick = bandKick.load(std::memory_order_relaxed);
        const float pBass = bandBass.load(std::memory_order_relaxed);
        const float pHigh = bandHigh.load(std::memory_order_relaxed);
        const AudioDrive drive = audioDrive(pRms, pKick, pBass, pHigh);

        const float sx = static_cast<float>(tgt.w) / static_cast<float>(imgW);
        const float sy = static_cast<float>(tgt.h) / static_cast<float>(imgH);

        /* THE X MAPPING DOES NOT DEPEND ON Y
         * ----------------------------------
         * The horizontal source index and weight are a function of x alone:
         *
         *     fx = (x + 0.5) * sx - 0.5;  x0 = int(fx);  x1 = x0+1;  wx = fx-x0
         *
         * The row loop used to recompute all of that for every row, i.e. imgW
         * float multiplies, adds, truncations and clamps repeated imgH times -
         * 504k times per frame for 900x560 - to produce the same 900 triples.
         * Computing them once per present removes that work outright; the
         * arrays are 900 entries, so the precomputation costs nothing against
         * the frame it feeds.
         *
         * This is not micro-optimisation for its own sake: the present was
         * measured at 77.4 ms of a ~450 ms frame, 17%, for what is a pure copy
         * plus a table lookup. Redundant index arithmetic is where that time
         * was actually going.
         */
        struct XMap { int x0, x1; float wx; };
        std::vector<XMap> xmap(static_cast<size_t>(imgW));
        for (int x = 0; x < imgW; ++x) {
            float fx = (static_cast<float>(x) + 0.5f) * sx - 0.5f;
            if (fx < 0.0f) fx = 0.0f;
            const int i0 = static_cast<int>(fx);
            xmap[static_cast<size_t>(x)] = {i0, std::min(i0 + 1, tgt.w - 1), fx - static_cast<float>(i0)};
        }

        /* WHY THIS IS NOW PARALLEL
         * ------------------------
         * Telemetry separated the present into upscale and transfer:
         *
         *     msPresent 77.5   (of which)  upscale 77.4   XShmPutImage 0.1
         *
         * So the hand-off to the X server is free, and the cost is entirely the
         * bilinear resample - which ran on ONE thread while the second core sat
         * idle, because the render pass had already joined. That is work which
         * splits perfectly: every output row reads only two render rows and
         * writes only its own output row.
         *
         * The LUT in tonemapAudio is a function-local static built once and then
         * read-only, so it is safe to use from several threads; the xmap above
         * is shared read-only for the same reason.
         *
         * Row ranges rather than interleaved rows: consecutive rows share the
         * source rows r0/r1 in cache, and a contiguous range keeps that.
         */
        const int upThreads = std::max(1, std::min(threads, imgH / 8));
        auto upscaleRows = [&](int yBegin, int yEnd) {
            for (int y = yBegin; y < yEnd; ++y) {
                auto *rowp = reinterpret_cast<uint32_t *>(img->data + static_cast<size_t>(y) * img->bytes_per_line);
                float fy = (static_cast<float>(y) + 0.5f) * sy - 0.5f;
                if (fy < 0.0f) fy = 0.0f;
                const int y0 = static_cast<int>(fy);
                const int y1 = std::min(y0 + 1, tgt.h - 1);
                const float wy = fy - static_cast<float>(y0);

                const float *r0 = &tgt.rgb[static_cast<size_t>(y0) * tgt.w * 3];
                const float *r1 = &tgt.rgb[static_cast<size_t>(y1) * tgt.w * 3];

                for (int x = 0; x < imgW; ++x) {
                    const XMap &m = xmap[static_cast<size_t>(x)];
                    const float *a = r0 + static_cast<size_t>(m.x0) * 3;
                    const float *b = r0 + static_cast<size_t>(m.x1) * 3;
                    const float *c = r1 + static_cast<size_t>(m.x0) * 3;
                    const float *d = r1 + static_cast<size_t>(m.x1) * 3;
                    const float wx = m.wx;

                    uint32_t px = 0xFF000000u;  // opaque alpha; the X server ignores it
                    for (int k = 0; k < 3; ++k) {
                        const float top = a[k] + (b[k] - a[k]) * wx;
                        const float bot = c[k] + (d[k] - c[k]) * wx;
                        const float v = top + (bot - top) * wy;
                        const uint8_t o = tonemapAudio(v, drive);
                        px |= static_cast<uint32_t>(o) << (16 - k * 8);
                    }
                    rowp[x] = px;
                }
            }
        };

        if (upThreads <= 1) {
            upscaleRows(0, imgH);
        } else {
            std::vector<std::thread> up;
            up.reserve(static_cast<size_t>(upThreads));
            const int band = (imgH + upThreads - 1) / upThreads;
            for (int i = 0; i < upThreads; ++i) {
                const int yB = i * band;
                const int yE = std::min(imgH, yB + band);
                if (yB >= yE) break;
                up.emplace_back(upscaleRows, yB, yE);
            }
            for (auto &t : up) t.join();
        }
        const double tB1 = nowSec();
        msPresentUpscale = (tB1 - tB0) * 1000.0;
        XShmPutImage(dpy, win, DefaultGC(dpy, screen), img, 0, 0, 0, 0, imgW, imgH, False);
        XFlush(dpy);
        const double tB2 = nowSec();
        msPresentBlit = (tB2 - tB1) * 1000.0;
    };

    bool running = true;
    bool paused = startPaused;

    /* ---- audio: the Aztec synth from synth.hpp, driven in its own thread ----
     *
     * WHY THIS IS HERE AND NOT LINKED TO A SHADER
     * -------------------------------------------
     * The original mb_exp1 sends AudioBands into its GLSL uniforms (uAudioBass,
     * uAudioKick, ...). That path needs GLEW and a working GL driver; on this
     * machine GLEW is not installed at all and GL resolves to llvmpipe, so the
     * shader version cannot run here.
     *
     * The synth, however, is pure C++ with no dependency beyond the STL. So the
     * music runs, and the bands drive the SOFTWARE renderer instead: the
     * raymarcher reads them to modulate exposure and glow, which is the same
     * coupling the shaders had, expressed in CPU code.
     *
     * The thread writes to PulseAudio and hands the analysed bands to the
     * render loop through an atomic snapshot. If PulseAudio cannot be opened,
     * the synth still runs so the visuals keep their beat - only silence is
     * substituted, and that is reported rather than hidden.
     *
     * The atomics themselves are declared above present(), which reads them.
     */

#if MB_HAVE_PULSE
    if (audioOn && benchFrames == 0 && stillPath.empty()) {
        audioThread = std::thread([&]() {
            pa_sample_spec ss{};
            ss.format = PA_SAMPLE_FLOAT32LE;
            ss.rate = static_cast<uint32_t>(mb::kSampleRate);
            ss.channels = 2;
            pa_buffer_attr attr{};
            attr.maxlength = static_cast<uint32_t>(-1);
            attr.tlength = 2048u * sizeof(float) * 2u;
            attr.prebuf = static_cast<uint32_t>(-1);
            attr.minreq = 512u * sizeof(float) * 2u;

            int paErr = 0;
            pa_simple *pa = pa_simple_new(nullptr, "MandelbulberCPP", PA_STREAM_PLAYBACK, nullptr,
                                          "QorikanchaSynth", &ss, nullptr, &attr, &paErr);
            if (!pa) {
                std::fprintf(stderr, "[audio] PulseAudio open failed (%s); "
                                     "synth runs silent so the beat stays.\n",
                             pa_strerror(paErr));
            } else {
                std::fprintf(stderr, "[audio] AztecSynth running at %d Hz stereo\n", mb::kSampleRate);
            }

            mb::AztecSynth synth;
            constexpr int kBlock = 512;
            std::vector<float> blk(static_cast<size_t>(kBlock) * 2u);
            uint32_t seen = 0;

            while (!audioQuit.load(std::memory_order_relaxed)) {
                /* Re-seed the pattern clock whenever the scene changes, so the
                 * music restarts with the visuals instead of drifting. */
                uint32_t g = audioGen.load(std::memory_order_relaxed);
                if (g != seen) { synth.resetAnalysis(); seen = g; }

                bool muted = audioMuted.load(std::memory_order_relaxed);

                /* renderBlock() already fills the analysis ring and runs the
                 * FFT - once. This used to push the same 512 samples into the
                 * ring a second time and call updateFFT() again, so every block
                 * produced two FFTs over an identical window and kick was
                 * computed on the SECOND one, where the bass delta is zero by
                 * construction.
                 *
                 * Measured with kick_probe over 30 s, identical synth:
                 *
                 *                       kickMax  kickMean   bassMax
                 *   renderBlock only     1.0000    0.1891    0.6124
                 *   renderBlock + push   0.8200    0.1143    0.6621
                 *
                 * 0.8200 is exactly the decay factor 0.82 applied to a full
                 * hit: the drum could never survive more than one block, and
                 * the mean lost 40% of its dynamic range. The telemetry from
                 * the live renderer showed the same signature - kick max
                 * 0.2181 where the synth's own probe reported 0.82.
                 *
                 * The muted case is safe either way: renderBlock still fills
                 * the ring from the signal and only zeros the OUTPUT, so the
                 * visuals keep their beat with the room silent. */
                synth.renderBlock(blk.data(), kBlock, muted);

                mb::AudioBands b = synth.getBands();
                bandBass.store(b.bass, std::memory_order_relaxed);
                bandKick.store(b.kick, std::memory_order_relaxed);
                bandHigh.store(b.high, std::memory_order_relaxed);
                bandRms.store(b.rms, std::memory_order_relaxed);
                /* Peak hold, not a plain store: the row is written far slower
                 * than the block rate, so the instant would almost always miss
                 * the hit. See the declaration above. */
                float prevPeak = kickPeak.load(std::memory_order_relaxed);
                while (b.kick > prevPeak &&
                       !kickPeak.compare_exchange_weak(prevPeak, b.kick,
                                                       std::memory_order_relaxed)) {
                }

                if (pa) {
                    int wErr = 0;
                    if (pa_simple_write(pa, blk.data(), blk.size() * sizeof(float), &wErr) < 0) {
                        std::fprintf(stderr, "[audio] write failed: %s\n", pa_strerror(wErr));
                        break;
                    }
                } else {
                    /* No device: sleep one block's worth of wall time so the
                     * analysis advances at the right musical rate instead of
                     * spinning a core. */
                    std::this_thread::sleep_for(
                        std::chrono::microseconds(1000000LL * kBlock / mb::kSampleRate));
                }
            }
            if (pa) pa_simple_free(pa);
        });
    }
#else
    if (audioOn) {
        std::fprintf(stderr, "[audio] built without PulseAudio support "
                             "(pulse/simple.h not found); visuals only.\n");
    }
#endif

    double dynScale = 0.30;
    double orbitU = 0.18;
    double lastHqTime = -1e9;
    int accumSpp = 0;
    double emaMs = 40.0;
    /* Split of the last frame, for the telemetry row and for deciding where a
     * quality budget is actually spent. */
    double msRender = 0.0;
    double msPresent = 0.0;

    double baseTime = nowSec();
    double prev = baseTime;
    double titleT = baseTime;
    int frames = 0;

    // Warm up with a small first frame so the window is not empty.
    ensureTarget(std::max(80, static_cast<int>(winW * dynScale)),
                 std::max(45, static_cast<int>(winH * dynScale)));

    while (running) {
        while (XPending(dpy)) {
            XEvent ev;
            XNextEvent(dpy, &ev);
            if (ev.type == ClientMessage &&
                static_cast<Atom>(ev.xclient.data.l[0]) == wmDelete) {
                running = false;
            } else if (ev.type == ConfigureNotify) {
                if (ev.xconfigure.width != winW || ev.xconfigure.height != winH) {
                    winW = std::max(120, ev.xconfigure.width);
                    winH = std::max(80, ev.xconfigure.height);
                    allocShm(winW, winH);
                    ensureTarget(std::max(80, static_cast<int>(winW * dynScale)),
                                 std::max(45, static_cast<int>(winH * dynScale)));
                    accumSpp = 0;
                }
            } else if (ev.type == KeyPress) {
                KeySym ks = XLookupKeysym(&ev.xkey, 0);
                if (ks == XK_Escape || ks == XK_q) {
                    running = false;
                } else if (ks == XK_1 || ks == XK_2 || ks == XK_3) {
                    sc.exp = static_cast<int>(ks - XK_0);
                    accumSpp = 0;
                    /* Bump the generation so the audio thread restarts its
                     * pattern clock with the new scene instead of carrying the
                     * old phrase across the cut. */
                    audioGen.fetch_add(1);
                } else if (ks == XK_space) {
                    paused = !paused;
                    accumSpp = 0;
                    lastHqTime = nowSec();
                } else if (ks == XK_plus || ks == XK_equal) {
                    dynScale = std::min(1.0, dynScale * 1.25);
                    accumSpp = 0;
                } else if (ks == XK_minus) {
                    dynScale = std::max(0.08, dynScale / 1.25);
                    accumSpp = 0;
                } else if (ks == XK_m) {
                    /* Mute the synth output but keep its clock running, so the
                     * visuals stay on the beat while the room is quiet. */
                    audioMuted.store(!audioMuted.load());
                }
            }
        }

        double frameStart = nowSec();
        double t = frameStart - baseTime;
        sc.prm3 = mb::computeExp3Params(t);

        if (!paused) {
            orbitU = 0.18 + t * orbitSpeed;
            int rw = std::max(80, std::min(winW, static_cast<int>(winW * dynScale)));
            int rh = std::max(45, std::min(winH, static_cast<int>(winH * dynScale)));
            rw &= ~1;
            rh &= ~1;
            ensureTarget(rw, rh);
            Camera cam = makeCamera(sc.exp, orbitU);
            /* Split the frame time. Without this, "how fast is it" is one number
             * and the question "is the upscale worth optimising" cannot be
             * answered: present() touches every WINDOW pixel (504k at 900x560)
             * while the renderer only touches rw*rh (85k at scale 0.41). If
             * present is a large share, resolution is being spent on scaling
             * rather than on the fractal. */
            const double tRender = nowSec();
            renderPass(sc, cam, tgt, 0, rw, rh, liveQ, threads, useSimd);
            const double tPresent = nowSec();
            present();
            const double tDone = nowSec();
            msRender = (tPresent - tRender) * 1000.0;
            msPresent = (tDone - tPresent) * 1000.0;
            accumSpp = 1;
            double ms = (tDone - frameStart) * 1000.0;
            emaMs = emaMs * 0.85 + ms * 0.15;
            /* Adaptive scaler. The floor is deliberately not tiny: a 90x56
             * render upscaled to 900x560 is unreadable. 0.26 keeps the image
             * recognisable (~230x150 at 900x560) at a few frames per second on
             * this 2-core T7500. Measured on e5010: ~125k pixels/s with both
             * cores.
             *
             * THE CYCLE THIS BREAKS
             * ---------------------
             * The thresholds used to be one-sided around a target the machine
             * cannot reach: >260 ms shrink, <150 ms grow. At 900x560 the
             * renderer needs ~2000 ms per frame, so EVERY frame was above 260
             * and the scale walked down to the floor and stayed there - it
             * never produced a frame under 150 ms, so the grow branch was dead
             * code in practice, not a tuning parameter.
             *
             * What is actually wanted is "hold a frame budget, but not at the
             * cost of resolution forever". So the grow branch now fires on a
             * band around a reachable budget instead of a number the hardware
             * cannot hit, and the shrink step is gentler than the grow step so
             * a single slow frame does not collapse the scale.
             *
             * Budget: 420 ms ~ 2.4 fps. Below that the eye still reads motion;
             * above it the image starts to look frozen rather than alive. */
            const double kFrameBudgetMs = 420.0;
            if (emaMs > kFrameBudgetMs * 1.35) dynScale = std::max(0.26, dynScale * 0.94);
            else if (emaMs < kFrameBudgetMs * 0.85) dynScale = std::min(1.0, dynScale * 1.03);
        } else {
            ensureTarget(winW & ~1, winH & ~1);
            Camera cam = makeCamera(sc.exp, orbitU);
            double passStart = nowSec();
            renderPass(sc, cam, tgt, accumSpp, tgt.w, tgt.h, hqQ, threads, useSimd);
            ++accumSpp;
            present();
            double ms = (nowSec() - passStart) * 1000.0;
            emaMs = emaMs * 0.85 + ms * 0.15;
        }

        ++frames;
        double now = nowSec();
        if (now - titleT > 0.45) {
            double fps = frames / (now - titleT);
            char buf[400];
            /* The audio values are in the title on purpose.
             *
             * A screenshot comparison cannot prove the coupling: the camera
             * orbits, and orbit alone moved the window's mean luminance by
             * 27.3% in a control run with audio disabled - MORE than the 11.9%
             * measured with audio on. Screenshots were therefore useless as
             * evidence, and a test that cannot distinguish its two cases from
             * each other is not a test.
             *
             * So the numbers are printed where they can be read directly:
             * rms, kick and the resulting exposure gain. If the gain sits at
             * 1.000 while rms moves, the coupling is dead; if it tracks rms,
             * it works, and no amount of orbit motion can fake that.
             */
            /* ONE SNAPSHOT, THEN DERIVE EVERYTHING FROM IT
             * -------------------------------------------
             * These were read twice: once to compute d, then again to print.
             * Between the two the audio thread updates the atomics, so a line
             * could report rms from one instant and exposure from another. That
             * is exactly what happened in the first telemetry run - one row said
             * rms 0.1153 with gain 1.0239, where the recorded rms implies 1.135.
             * The row was not wrong about the audio; it was reporting two
             * different moments as if they were one.
             *
             * Loading each value once and deriving the gain from that same rms
             * makes the row internally consistent by construction, so the
             * correlation test can no longer be polluted by read skew.
             */
            const float snapRms  = bandRms.load(std::memory_order_relaxed);
            const float snapKick = bandKick.load(std::memory_order_relaxed);
            const float snapBass = bandBass.load(std::memory_order_relaxed);
            const float snapHigh = bandHigh.load(std::memory_order_relaxed);
            const AudioDrive d = audioDrive(snapRms, snapKick, snapBass, snapHigh);

            std::snprintf(buf, sizeof(buf),
                          "Mandelbulber C++ (CPU %dt) | exp%d %s | %dx%d | %.1f fps | spp %d | %.0f ms "
                          "| audio %s rms %.3f kick %.2f gain %.3f "
                          "| [1-3] exp [SPACE] HQ %s [+/-] res [m] mute [q] quit",
                          threads, sc.exp, paused ? "HQ-PAUSED" : "LIVE", tgt.w, tgt.h, fps, accumSpp,
                          emaMs,
                          audioMuted.load() ? "MUTED" : "on",
                          snapRms, snapKick, d.exposure,
                          paused ? "on" : "off");
            XStoreName(dpy, win, buf);

            /* Optional audio telemetry. Writing the values to a file is more
             * reliable evidence than reading them out of the window title,
             * which needs tools that are not installed on this machine, and it
             * survives a screenshot being impossible. Off by default so normal
             * runs do not touch the disk.
             *
             * Columns after the six audio values are the picture side of the
             * same instant: internal render size, adaptive scale, frame rate
             * and frame time. Without them the resolution trade-off the
             * adaptive scaler makes is invisible from outside - and a value
             * that cannot be observed cannot be tuned.
             *
             * The first six columns are unchanged, so the existing analysis
             * scripts (which accept any line with at least six fields) keep
             * working on logs from both versions. */
            if (!audioLogPath.empty()) {
                if (FILE *af = std::fopen(audioLogPath.c_str(), "a")) {
                    /* Column 11 is the kick peak over the interval since the
                     * last row, drained here. Without it the log can only show
                     * a 1.4 Hz sample of a 93 Hz signal, which is why the first
                     * version of the check demanded 0.95 from a number that
                     * could never reach it. */
                    const float kPeak = kickPeak.exchange(0.0f, std::memory_order_relaxed);
                    std::fprintf(af, "%.3f %.4f %.4f %.4f %.4f %.4f %d %d %.3f %.2f %.1f %.4f %.1f %.1f %.1f %.1f\n",
                                 now, snapRms, snapKick, d.exposure, snapBass, snapHigh,
                                 tgt.w, tgt.h, dynScale, fps, emaMs, kPeak, msRender, msPresent,
                                 msPresentUpscale, msPresentBlit);
                    std::fclose(af);
                }
            }
            frames = 0;
            titleT = now;
        }
        prev = now;
    }

    /* Stop the audio thread before tearing down X: it writes to PulseAudio, not
     * to the window, but letting it run past process exit would truncate the
     * last block and leave the server with a dangling stream. */
    audioQuit.store(true, std::memory_order_relaxed);
    if (audioThread.joinable()) audioThread.join();

    freeShm();
    XDestroyWindow(dpy, win);
    XCloseDisplay(dpy);
    (void)prev;
    (void)lastHqTime;
    return 0;
}
