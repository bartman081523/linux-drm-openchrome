#pragma once

#include <cmath>
#include <cstdint>

namespace mb {

struct Vec3 {
    double x = 0.0, y = 0.0, z = 0.0;
    Vec3 operator+(const Vec3 &o) const { return {x + o.x, y + o.y, z + o.z}; }
    Vec3 operator-(const Vec3 &o) const { return {x - o.x, y - o.y, z - o.z}; }
    Vec3 operator*(double s) const { return {x * s, y * s, z * s}; }
};

inline double dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline double length(Vec3 a) { return std::sqrt(dot(a, a)); }
inline Vec3 normalize(Vec3 a) {
    double l = length(a);
    return (l > 1e-12) ? a * (1.0 / l) : Vec3{0.0, 0.0, 1.0};
}
inline Vec3 cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

inline double halton(uint32_t idx, uint32_t base) {
    double f = 1.0, r = 0.0;
    uint32_t i = idx + 1;
    while (i > 0) {
        f /= static_cast<double>(base);
        r += f * static_cast<double>(i % base);
        i /= base;
    }
    return r;
}

// Exact CPU mirror of Experiment 2 Hybrid (AmazingBox + Menger Sponge) for camera placement & probing
inline double evalExp2HybridCPU(Vec3 pos) {
    double cx = pos.x, cy = pos.y, cz = pos.z;
    double zx = cx, zy = cy, zz = cz;
    double dr = 1.0;

    constexpr double boxScale = -1.72;
    constexpr double minR2 = 0.32;
    constexpr double fixedR2 = 1.02;
    constexpr double foldX = 1.04, foldY = 0.96, foldZ = 1.04;
    constexpr double mX = 1.12, mY = 0.98, mZ = 0.58;

    for (int i = 0; i < 11; ++i) {
        zx = std::clamp(zx, -foldX, foldX) * 2.0 - zx;
        zy = std::clamp(zy, -foldY, foldY) * 2.0 - zy;
        zz = std::clamp(zz, -foldZ, foldZ) * 2.0 - zz;

        double r2 = zx * zx + zy * zy + zz * zz;
        if (r2 < minR2) {
            double m = fixedR2 / minR2;
            zx *= m; zy *= m; zz *= m; dr *= m;
        } else if (r2 < fixedR2) {
            double m = fixedR2 / r2;
            zx *= m; zy *= m; zz *= m; dr *= m;
        }

        if (i == 1 || i == 4 || i == 7) {
            zx = std::abs(zx); zy = std::abs(zy); zz = std::abs(zz);
            if (zx < zy) std::swap(zx, zy);
            if (zx < zz) std::swap(zx, zz);
            if (zy < zz) std::swap(zy, zz);
            constexpr double ms = 2.55;
            zx = zx * ms - mX * (ms - 1.0);
            zy = zy * ms - mY * (ms - 1.0);
            zz = zz * ms - mZ * (ms - 1.0);
            if (zz < -0.5 * mZ * (ms - 1.0)) zz += mZ * (ms - 1.0);
            dr *= ms;
        } else {
            zx = zx * boxScale + cx;
            zy = zy * boxScale + cy;
            zz = zz * boxScale + cz;
            dr = dr * std::abs(boxScale) + 1.0;
        }
        if (zx * zx + zy * zy + zz * zz > 144.0) break;
    }
    double r = std::sqrt(zx * zx + zy * zy + zz * zz);
    return (r - 0.35) / std::max(dr, 1e-5);
}

struct Exp3Params {
    Vec3 foldLim{1.04, 0.96, 1.04};
    Vec3 mengerOff{1.12, 0.98, 0.58};
    double boxScale = -1.72;
    double twist = 0.0;
    double zoomScale = 1.0;
};

inline Exp3Params computeExp3Params(double t) {
    Exp3Params p;
    p.foldLim = {
        1.04 + 0.06 * std::sin(t * 0.061),
        0.96 + 0.05 * std::cos(t * 0.047),
        1.04 + 0.06 * std::sin(t * 0.053 + 1.1)
    };
    p.mengerOff = {
        1.12 + 0.07 * std::sin(t * 0.039),
        0.98 + 0.06 * std::cos(t * 0.043),
        0.58 + 0.05 * std::sin(t * 0.031)
    };
    p.boxScale = -1.72 - 0.08 * std::sin(t * 0.037);
    p.twist = 0.035 * std::sin(t * 0.029);
    // Smooth morph inside dense temple architecture without scaling away from origin
    p.zoomScale = 1.0;
    return p;
}

inline double evalExp3HybridCPU(Vec3 worldPos, const Exp3Params &p, int maxIters = 12) {
    double cx = worldPos.x / p.zoomScale;
    double cy = worldPos.y / p.zoomScale;
    double cz = worldPos.z / p.zoomScale;
    double zx = cx, zy = cy, zz = cz;
    double dr = 1.0;

    constexpr double minR2 = 0.30;
    constexpr double fixedR2 = 1.02;
    double cosA = std::cos(p.twist), sinA = std::sin(p.twist);

    for (int i = 0; i < maxIters; ++i) {
        zx = std::clamp(zx, -p.foldLim.x, p.foldLim.x) * 2.0 - zx;
        zy = std::clamp(zy, -p.foldLim.y, p.foldLim.y) * 2.0 - zy;
        zz = std::clamp(zz, -p.foldLim.z, p.foldLim.z) * 2.0 - zz;

        double r2 = zx * zx + zy * zy + zz * zz;
        if (r2 < minR2) {
            double m = fixedR2 / minR2;
            zx *= m; zy *= m; zz *= m; dr *= m;
        } else if (r2 < fixedR2) {
            double m = fixedR2 / r2;
            zx *= m; zy *= m; zz *= m; dr *= m;
        }

        if (i == 1 || i == 4 || i == 7 || i == 10 || i == 13) {
            zx = std::abs(zx); zy = std::abs(zy); zz = std::abs(zz);
            if (zx < zy) std::swap(zx, zy);
            if (zx < zz) std::swap(zx, zz);
            if (zy < zz) std::swap(zy, zz);
            constexpr double ms = 2.55;
            zx = zx * ms - p.mengerOff.x * (ms - 1.0);
            zy = zy * ms - p.mengerOff.y * (ms - 1.0);
            zz = zz * ms - p.mengerOff.z * (ms - 1.0);
            if (zz < -0.5 * p.mengerOff.z * (ms - 1.0)) zz += p.mengerOff.z * (ms - 1.0);
            double nx = zx * cosA - zy * sinA;
            double ny = zx * sinA + zy * cosA;
            zx = nx; zy = ny;
            dr *= ms;
        } else {
            zx = zx * p.boxScale + cx;
            zy = zy * p.boxScale + cy;
            zz = zz * p.boxScale + cz;
            dr = dr * std::abs(p.boxScale) + 1.0;
        }
        if (zx * zx + zy * zy + zz * zz > 100.0) break;
    }
    double r = std::sqrt(zx * zx + zy * zy + zz * zz);
    return ((r - 0.35) / std::max(dr, 1e-5)) * p.zoomScale;
}

inline double marchRayCPU(Vec3 ro, Vec3 rd, const Exp3Params &prm, double scale = 1.0, double maxRelT = 10.0) {
    double tRel = 0.04;
    for (int i = 0; i < 32; ++i) {
        double dRel = evalExp3HybridCPU(ro + rd * (tRel * scale), prm, 12) / scale;
        if (dRel < 0.025) return tRel;
        tRel += dRel * 0.62;
        if (tRel > maxRelT) break;
    }
    return -1.0;
}

// Smooth cinema-grade autopilot that dives continuously deeper into Menger/AmazingBox interiors.
// Uses a volumetric near-plane collision capsule (prevents wall clipping at FOV edges),
// continuous monotonic inward scaling, and critically-damped softmax steering.
class FractalFlightPilot {
public:
    Vec3 pos{0.34, -2.42, -2.58};
    Vec3 fwd = normalize({-0.14, 0.38, 0.91});
    Vec3 up{0.0, 1.0, 0.0};
    Vec3 fwdVel{0.0, 0.0, 0.0};
    double localScale = 1.0;
    bool reversingScale = false;
    double lastDE = 1.0;       // Minimum capsule clearance relative to localScale
    double lastLookHitT = 2.5; // Scale-relative forward visual distance
    double lastTurnRate = 0.0; // rad/s for stability diagnostics

    void reset() {
        pos = {0.34, -2.42, -2.58};
        fwd = normalize({-0.14, 0.38, 0.91});
        up = {0.0, 1.0, 0.0};
        fwdVel = {0.0, 0.0, 0.0};
        localScale = 1.0;
        reversingScale = false;
    }

    void step(double dt, double t, const Exp3Params &prm, double speedBoost = 1.0) {
        dt = std::clamp(dt, 0.001, 0.045);
        const Vec3 prevFwd = fwd;

        auto evalScaled = [&](Vec3 p) {
            return evalExp3HybridCPU(p, prm, 12);
        };

        auto measureCapsuleRel = [&](Vec3 p, Vec3 *worstPoint) -> double {
            Vec3 r = normalize(cross(fwd, Vec3{0.0, 1.0, 0.0}));
            Vec3 u = cross(r, fwd);
            const double off = 0.09 * localScale;
            const double fwdOff = 0.06 * localScale;
            const Vec3 pts[5] = {
                p,
                p + fwd * fwdOff + r * off,
                p + fwd * fwdOff - r * off,
                p + fwd * fwdOff + u * off,
                p + fwd * fwdOff - u * off
            };
            double minD = 1e9;
            if (worstPoint) *worstPoint = p;
            for (const Vec3 &q : pts) {
                double dVal = evalScaled(q) / localScale;
                if (dVal < minD) {
                    minD = dVal;
                    if (worstPoint) *worstPoint = q;
                }
            }
            return minD;
        };

        // Monotonic capsule clearance projector: evaluates {grad(worstPt), grad(pos), radialAway}
        // and picks whichever step strictly maximizes capsule clearance (never stalls on side pillars!).
        auto gradAt = [&](Vec3 q) -> Vec3 {
            const double e = 0.010 * localScale;
            double gx = evalScaled({q.x + e, q.y, q.z}) - evalScaled({q.x - e, q.y, q.z});
            double gy = evalScaled({q.x, q.y + e, q.z}) - evalScaled({q.x, q.y - e, q.z});
            double gz = evalScaled({q.x, q.y, q.z + e}) - evalScaled({q.x, q.y, q.z - e});
            return normalize({gx, gy, gz});
        };

        auto enforceClearance = [&](int maxReps, double minCapRel) -> Vec3 {
            Vec3 lastN{0.0, 0.0, 0.0};
            for (int rep = 0; rep < maxReps; ++rep) {
                Vec3 worstPt;
                double capRel = measureCapsuleRel(pos, &worstPt);
                if (capRel >= minCapRel) break;

                double baseStep = std::max(0.025, (minCapRel + 0.03 - capRel)) * localScale * 0.75;
                Vec3 candDirs[3] = {
                    gradAt(pos),
                    gradAt(worstPt),
                    (length(pos - worstPt) > 1e-9) ? normalize(pos - worstPt) : gradAt(pos)
                };
                Vec3 bestPos = pos;
                double bestCap = capRel;
                Vec3 bestDir = candDirs[0];
                static constexpr double kSteps[3] = {1.0, 0.40, 0.15};
                for (double mult : kSteps) {
                    for (const Vec3 &dir : candDirs) {
                        Vec3 trial = pos + dir * (baseStep * mult);
                        double c = measureCapsuleRel(trial, nullptr);
                        if (c > bestCap) {
                            bestCap = c;
                            bestPos = trial;
                            bestDir = dir;
                        }
                    }
                    if (bestCap > capRel + 0.01) break;
                }
                if (bestCap <= capRel) {
                    // Trapped between two narrow canyon walls -> smoothly scale down to clear both!
                    localScale = std::max(2.2e-4, localScale * 0.90);
                    continue;
                }
                pos = bestPos;
                lastN = bestDir;
            }
            return lastN;
        };

        double d = evalScaled(pos);
        double dRel = d / localScale;

        // Smooth monotonic dive (~5.8%/s) keeping smooth progress over 60+ seconds without premature reversal
        if (!reversingScale) {
            if (dRel < 0.45) {
                double tightTarget = std::max(2.2e-4, d * 1.45);
                if (tightTarget < localScale) {
                    localScale += (tightTarget - localScale) * std::min(1.0, 1.4 * dt);
                }
                localScale *= std::exp(-0.052 * dt);
            } else if (dRel <= 1.75) {
                localScale *= std::exp(-0.058 * dt);
            }
            if (localScale <= 2.4e-4) reversingScale = true;
        } else {
            double capNow = measureCapsuleRel(pos, nullptr);
            if (capNow > 0.55) {
                localScale = std::min(0.65, localScale * std::exp(0.10 * dt));
            }
            if (localScale >= 0.65) reversingScale = false;
        }
        localScale = std::clamp(localScale, 2.2e-4, 1.0);

        Vec3 avoidNormal = enforceClearance(8, 0.25);
        dRel = measureCapsuleRel(pos, nullptr);

        // Steering ray-range strictly inside GPU maxDist (15.0 < 22.0) -> keeps structures foregrounded!
        static constexpr double kProbeYaw[9]   = {0.0, -0.34,  0.34,  0.0,   0.0, -0.66,  0.66, -0.28,  0.28};
        static constexpr double kProbePitch[9] = {0.0,  0.0,   0.0,  -0.30,  0.30, 0.0,   0.0,  -0.24,  0.24};

        Vec3 worldUp{0.0, 1.0, 0.0};
        Vec3 curRight = normalize(cross(fwd, worldUp));
        Vec3 curUp = cross(curRight, fwd);
        Vec3 toCore = normalize(Vec3{0.0, -0.25, 0.0} - pos);

        Vec3 weightedDir{0.0, 0.0, 0.0};
        double weightSum = 0.0;
        const double idealHit = (dRel > 1.4) ? 4.2 : 6.8;
        for (int i = 0; i < 9; ++i) {
            Vec3 cand = normalize(fwd + curRight * kProbeYaw[i] + curUp * kProbePitch[i]);
            double dMid  = evalScaled(pos + cand * (0.60 * localScale)) / localScale;
            double dFar  = evalScaled(pos + cand * (1.45 * localScale)) / localScale;
            double hitT  = marchRayCPU(pos, cand, prm, localScale, 15.0);

            double s = std::min(dMid, 1.3) * 1.8 + std::min(dFar, 1.9) * 1.5;
            if (dMid < 0.26) s -= 7.0;
            if (hitT < 0.0) s -= 9.0; // Strictly reject directions with no geometry inside GPU range!
            else            s += 3.2 - std::abs(hitT - idealHit) * 0.22;
            if (length(pos) > 1.4) s += dot(cand, toCore) * 2.8;
            s -= 0.14 * (kProbeYaw[i] * kProbeYaw[i] + kProbePitch[i] * kProbePitch[i]);

            double w = std::exp(std::clamp(s * 1.15, -9.0, 7.0));
            weightedDir = weightedDir + cand * w;
            weightSum += w;
        }
        Vec3 targetDir = (weightSum > 1e-8) ? normalize(weightedDir) : toCore;
        targetDir = normalize(targetDir + curRight * (0.10 * std::sin(t * 0.14)) + curUp * (0.04 * std::cos(t * 0.11)));
        if (length(avoidNormal) > 0.5 && dot(targetDir, avoidNormal) < 0.28) {
            targetDir = normalize(targetDir + avoidNormal * 0.72);
        }

        // Critically-damped 2nd-order angular spring (strict max angular rate <= 0.34 rad/s)
        Vec3 err = targetDir - fwd;
        fwdVel = (fwdVel + err * (2.8 * dt)) * std::exp(-5.6 * dt);
        double speedVel = length(fwdVel);
        if (speedVel > 0.34) fwdVel = fwdVel * (0.34 / speedVel);
        fwd = normalize(fwd + fwdVel * dt);

        Vec3 flatRight = normalize(cross(fwd, worldUp));
        up = cross(flatRight, fwd);

        double dStepFwd = evalScaled(pos + fwd * (0.45 * localScale)) / localScale;
        double fwdClear = std::clamp((dStepFwd - 0.24) * 1.4, 0.24, 1.0);
        double chamberBoost = (dRel > 1.4 && dStepFwd > 0.75) ? std::min(2.1, 1.0 + (dRel - 1.4) * 0.85) : 1.0;
        double spdRel = std::clamp((0.80 + 0.34 * std::min(dRel, 1.4)) * fwdClear * chamberBoost, 0.24, 1.95) * speedBoost;
        pos = pos + fwd * (spdRel * localScale * dt);

        enforceClearance(8, 0.25);

        lastDE = measureCapsuleRel(pos, nullptr);
        lastLookHitT = marchRayCPU(pos, fwd, prm, localScale, 16.0);
        double dotClamped = std::clamp(dot(prevFwd, fwd), -1.0, 1.0);
        lastTurnRate = std::acos(dotClamped) / dt;
    }
};

} // namespace mb
