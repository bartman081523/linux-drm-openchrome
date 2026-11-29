#pragma once

namespace mb {

// Experiment 4: Finale Audio-Visual Mandelbulber-3D Inka Universe Shader
// Dual-Mode Quality + Scale-Relative Deep Dive (uLocalScale + hi/lo precision split):
//  - uFastLive == 1: Interactive >= 30 FPS flight (trap-free deFast raymarch, 44 steps, 2-tap AO, 5-step shadow, zero-shimmer AA)
//  - uFastLive == 0: Studio Monte-Carlo Mode (112 steps, 4-step refine, 4-tap AO, 28-step shadow, reflection bounce, 2-tap god-rays, DOF)
inline const char *kExp4FinaleFrag = R"GLSL(#version 330 core
in vec2 vUV;
out vec4 FragColor;

uniform vec2 uRes;
uniform vec3 uCamPos;
uniform vec3 uCamPosLo;
uniform float uLocalScale;
uniform vec3 uCamFwd;
uniform vec3 uCamRight;
uniform vec3 uCamUp;
uniform float uFov;
uniform float uFocusDist;
uniform float uAperture;
uniform float uSampleIdx;
uniform float uTime;
uniform int uFastLive;

uniform vec3 uFoldLim;
uniform vec3 uMengerOff;
uniform float uBoxScale;
uniform float uTwist;
uniform float uZoomScale;
uniform float uAudioBass;
uniform float uAudioMid;
uniform float uAudioHigh;
uniform float uAudioKick;

vec2 hash22(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * vec3(0.1031, 0.1030, 0.0973));
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.xx + p3.yz) * p3.zy);
}

vec2 sampleSeq(vec2 pixCoord, float sIdx, float salt) {
    vec2 bn = hash22(pixCoord + vec2(sIdx * 19.73, salt * 37.1));
    return fract(vec2(0.754877666, 0.569840291) * (sIdx + 1.0) + bn);
}

mat2 rot2(float a) {
    float c = cos(a), s = sin(a);
    return mat2(c, -s, s, c);
}

// Convert camera-relative offset into full-precision fractal space
vec3 relToWorld(vec3 relP) {
    return uCamPos + (uCamPosLo + relP * uLocalScale);
}

// Fast scalar DE (NO trap updates in inner loop!) for hot raymarch/AO/shadow paths
float deFastRelIters(vec3 relP, int capIters, float bail2) {
    vec3 c = relToWorld(relP) / uZoomScale;
    vec3 z = c;
    float dr = 1.0;

    const float minR2 = 0.30;
    const float fixedR2 = 1.02;
    mat2 rm = rot2(uTwist);

    for (int i = 0; i < 16; i++) {
        if (i >= capIters) break;
        z = clamp(z, -uFoldLim, uFoldLim) * 2.0 - z;
        float r2 = dot(z, z);
        if (r2 < minR2) {
            float m = fixedR2 / minR2;
            z *= m; dr *= m;
        } else if (r2 < fixedR2) {
            float m = fixedR2 / r2;
            z *= m; dr *= m;
        }

        if (i == 1 || i == 4 || i == 7 || i == 10 || i == 13) {
            z = abs(z);
            if (z.x < z.y) z.xy = z.yx;
            if (z.x < z.z) z.xz = z.zx;
            if (z.y < z.z) z.yz = z.zy;
            const float ms = 2.55;
            z = z * ms - uMengerOff * (ms - 1.0);
            if (z.z < -0.5 * uMengerOff.z * (ms - 1.0)) {
                z.z += uMengerOff.z * (ms - 1.0);
            }
            z.xy = rm * z.xy;
            dr *= ms;
        } else {
            z = z * uBoxScale + c;
            dr = dr * abs(uBoxScale) + 1.0;
        }

        if (dot(z, z) > bail2) break;
    }

    float dWorld = ((length(z) - 0.35) / max(dr, 1e-5)) * uZoomScale;
    return dWorld / max(uLocalScale, 1e-6);
}

// Exact CPU-parity DE (`12` iterations, bailout `100.0`) so GPU geometry matches CPU autopilot 100%!
float deFastRel(vec3 relP) {
    return deFastRelIters(relP, 12, 100.0);
}

float deCoarseRel(vec3 relP) {
    int capIters = (uFastLive != 0) ? 10 : 12;
    return deFastRelIters(relP, capIters, 100.0);
}

// Orbit-trap evaluation called ONCE at final surface hit (matching DE 12 iterations & bailout 100.0)
vec4 evalTrapRel(vec3 relP) {
    vec3 c = relToWorld(relP) / uZoomScale;
    vec3 z = c;
    vec4 trap = vec4(1e5);

    const float minR2 = 0.30;
    const float fixedR2 = 1.02;
    const int maxIters = 12;
    mat2 rm = rot2(uTwist);

    for (int i = 0; i < 16; i++) {
        if (i >= maxIters) break;
        z = clamp(z, -uFoldLim, uFoldLim) * 2.0 - z;
        float r2 = dot(z, z);
        if (r2 < minR2) z *= (fixedR2 / minR2);
        else if (r2 < fixedR2) z *= (fixedR2 / r2);

        if (i == 1 || i == 4 || i == 7 || i == 10 || i == 13) {
            z = abs(z);
            if (z.x < z.y) z.xy = z.yx;
            if (z.x < z.z) z.xz = z.zx;
            if (z.y < z.z) z.yz = z.zy;
            const float ms = 2.55;
            z = z * ms - uMengerOff * (ms - 1.0);
            if (z.z < -0.5 * uMengerOff.z * (ms - 1.0)) {
                z.z += uMengerOff.z * (ms - 1.0);
            }
            z.xy = rm * z.xy;
        } else {
            z = z * uBoxScale + c;
        }

        trap.x = min(trap.x, dot(z, z));
        trap.y = min(trap.y, abs(z.x - z.y));
        trap.z = min(trap.z, abs(z.z));
        trap.w = min(trap.w, length(z.xy));
        if (dot(z, z) > 100.0) break;
    }
    return trap;
}

vec3 calcNormal(vec3 p, float tDist) {
    float eps = (uFastLive != 0) ? max(0.0022, 0.0034 * tDist) : max(0.00075, 0.00145 * tDist);
    const vec2 k = vec2(1.0, -1.0);
    return normalize(
        k.xyy * deFastRel(p + k.xyy * eps) +
        k.yyx * deFastRel(p + k.yyx * eps) +
        k.yxy * deFastRel(p + k.yxy * eps) +
        k.xxx * deFastRel(p + k.xxx * eps)
    );
}

float calcAO(vec3 pos, vec3 nor, float tDist, int taps) {
    float baseH = clamp(0.024 + 0.034 * tDist, 0.024, 0.28);
    float occ = 0.0;
    float w = 0.56;
    float h = baseH;
    for (int i = 0; i < 4; i++) {
        if (i >= taps) break;
        float d = deCoarseRel(pos + nor * h);
        occ += clamp((h - d) / h, 0.0, 1.0) * w;
        h *= 2.25;
        w *= 0.50;
    }
    return clamp(1.0 - 1.08 * occ, 0.10, 1.0);
}

float traceShadow(vec3 ro, vec3 rd, float maxT, int steps) {
    float res = 1.0;
    float t = 0.016;
    for (int i = 0; i < 28; i++) {
        if (i >= steps) break;
        float h = deCoarseRel(ro + rd * t);
        if (h < 0.0008) return 0.0;
        res = min(res, 8.0 * h / t);
        t += clamp(h, 0.018, 0.44);
        if (t > maxT) break;
    }
    return clamp(res, 0.0, 1.0);
}

vec3 envSky(vec3 rd, vec3 sunDir) {
    float y = clamp(rd.y * 0.5 + 0.5, 0.0, 1.0);
    vec3 horizon = vec3(0.32, 0.23, 0.19);
    vec3 zenith = vec3(0.035, 0.075, 0.18);
    vec3 sky = mix(horizon, zenith, pow(y, 0.62));
    float sunAmt = max(dot(rd, sunDir), 0.0);
    sky += vec3(3.4, 2.2, 1.1) * pow(sunAmt, 44.0) * (1.0 + 0.30 * uAudioBass);
    sky += vec3(0.82, 0.45, 0.18) * pow(sunAmt, 5.0);
    return sky;
}

bool raymarchFast(vec3 ro, vec3 rd, float maxT, float pxCone, int maxSteps, int refineSteps, float stepMul, out float outT) {
    float t = 0.005;
    float prevT = t;
    float lastD = 1e5;
    float coneScale = (uFastLive != 0) ? 1.35 : 0.92;
    float minThresh = (uFastLive != 0) ? 0.0011 : 0.00060;
    for (int i = 0; i < 112; i++) {
        if (i >= maxSteps) break;
        float d = deFastRel(ro + rd * t);
        lastD = d;
        float thresh = max(minThresh, pxCone * t * coneScale);
        if (d < thresh) {
            float lo = prevT, hi = t;
            for (int k = 0; k < 4; k++) {
                if (k >= refineSteps) break;
                float mid = 0.5 * (lo + hi);
                if (deFastRel(ro + rd * mid) < thresh) hi = mid;
                else lo = mid;
            }
            outT = hi;
            return true;
        }
        prevT = t;
        t += d * stepMul;
        if (t > maxT) break;
    }
    // Close grazing fallback prevents punching sky holes through solid stone silhouettes!
    if (lastD < 0.08 && t < maxT) {
        outT = t;
        return true;
    }
    return false;
}

vec3 shadeSurface(vec3 p, vec3 n, vec3 rd, vec4 trap, vec3 sunDir, float tHit, int aoTaps, int shSteps, float shMaxT) {
    float ao = calcAO(p, n, tHit, aoTaps);
    float nDotL = max(dot(n, sunDir), 0.0);
    float sh = 0.0;
    if (nDotL > 0.002) {
        if (uFastLive != 0) {
            // Single-tap directional penumbra avoids hard binary shadow speckling & cuts ALU 3x
            sh = clamp(deCoarseRel(p + sunDir * 0.25) * 3.2 + 0.18, 0.12, 1.0);
        } else {
            sh = traceShadow(p + n * 0.004, sunDir, shMaxT, shSteps);
        }
    }

    vec3 obsidian = vec3(0.048, 0.050, 0.068);
    vec3 sandstone = vec3(0.70, 0.56, 0.39);
    vec3 inkaGold = vec3(1.00, 0.72, 0.24);
    vec3 turquoise = vec3(0.05, 0.58, 0.48);

    float trapStone = smoothstep(0.14, 0.88, trap.w * 0.58);
    float trapGold = smoothstep(0.018, 0.20, trap.y);
    float trapJade = exp(-trap.z * 62.0) * (1.0 - smoothstep(0.006, 0.06, trap.y));

    vec3 albedo = mix(obsidian, sandstone, trapStone);
    albedo = mix(albedo, inkaGold, (1.0 - trapGold) * 0.78);
    float metallic = mix(0.10, 0.78, (1.0 - trapGold));

    vec3 direct = vec3(2.25, 1.78, 1.24) * nDotL * sh;
    vec3 skyAmb = mix(vec3(0.07, 0.10, 0.17), vec3(0.22, 0.32, 0.48), clamp(n.y * 0.5 + 0.5, 0.0, 1.0)) * 0.78;
    vec3 underGlow = vec3(0.46, 0.25, 0.09) * (0.45 + 0.55 * clamp(-n.y, 0.0, 1.0)) * (0.72 + 0.45 * uAudioMid);

    vec3 halfV = normalize(sunDir - rd);
    float specExp = (uFastLive != 0) ? 16.0 : 40.0;
    float spec = pow(max(dot(n, halfV), 0.0), specExp) * sh;
    float fres = mix(0.04, 0.85, pow(1.0 - max(dot(-rd, n), 0.0), 4.0));

    vec3 col = albedo * (1.0 - metallic * 0.52) * (direct + skyAmb + underGlow) * ao;
    col += mix(vec3(1.0), inkaGold, metallic) * spec * 1.15 * ao;
    col += turquoise * trapJade * (0.22 + 0.45 * uAudioBass + 0.65 * uAudioKick) * (0.45 + 0.55 * ao);
    col += inkaGold * fres * (0.22 + 0.24 * uAudioHigh) * ao;
    return col;
}

void main() {
    vec2 pixCoord = gl_FragCoord.xy;
    vec2 jitter = (uFastLive != 0) ? vec2(0.0) : (sampleSeq(pixCoord, uSampleIdx, 1.0) - 0.5);
    vec2 lensRnd = sampleSeq(pixCoord, uSampleIdx, 2.0);
    vec2 sunRnd = sampleSeq(pixCoord, uSampleIdx, 3.0);

    vec2 subUV = ((pixCoord + jitter) - 0.5 * uRes) / uRes.y;
    float fovDyn = uFov - 0.035 * uAudioKick;
    vec3 rdPinhole = normalize(subUV.x * uCamRight + subUV.y * uCamUp + fovDyn * uCamFwd);

    // Camera-relative ray origin is (0,0,0) in fast mode -> full floating-point range at infinite depth!
    vec3 ro = vec3(0.0);
    vec3 rd = rdPinhole;
    if (uFastLive == 0 && uAperture > 0.0001) {
        float rLens = sqrt(lensRnd.x) * uAperture;
        float aLens = 6.283185307 * lensRnd.y;
        vec3 lensOffset = uCamRight * (cos(aLens) * rLens) + uCamUp * (sin(aLens) * rLens);
        vec3 focusPt = rdPinhole * uFocusDist;
        ro = lensOffset;
        rd = normalize(focusPt - ro);
    }

    vec3 sunBase = normalize(vec3(0.55 * cos(uTime * 0.05), 0.70, 0.48 * sin(uTime * 0.05) + 0.35));
    vec3 sunDir = sunBase;
    if (uFastLive == 0) {
        vec3 s1 = normalize(cross(sunBase, vec3(0.0, 1.0, 0.0)));
        vec3 s2 = cross(sunBase, s1);
        float sr = sqrt(sunRnd.x) * 0.028;
        float sa = 6.283185307 * sunRnd.y;
        sunDir = normalize(sunBase + s1 * (cos(sa) * sr) + s2 * (sin(sa) * sr));
    }

    int rSteps = (uFastLive != 0) ? 34 : 112;
    int refSteps = (uFastLive != 0) ? 2 : 4;
    int aoTaps = (uFastLive != 0) ? 2 : 4;
    int shSteps = (uFastLive != 0) ? 1 : 28;
    float stepMul = (uFastLive != 0) ? 0.68 : 0.48;
    float shMaxT = (uFastLive != 0) ? 2.4 : 6.0;
    float maxDist = (uFastLive != 0) ? 22.0 : 28.0;

    float pxCone = 1.0 / (uRes.y * fovDyn);
    float tHit = 0.0;
    bool hit = raymarchFast(ro, rd, maxDist, pxCone, rSteps, refSteps, stepMul, tHit);

    vec3 skyCol = envSky(rd, sunBase);
    vec3 col = skyCol;
    float fogDist = hit ? tHit : maxDist;

    if (hit) {
        vec3 p = ro + rd * tHit;
        vec3 n = calcNormal(p, tHit);
        vec4 trap = evalTrapRel(p);
        col = shadeSurface(p, n, rd, trap, sunDir, tHit, aoTaps, shSteps, shMaxT);

        float reflW = mix(0.06, 0.34, 1.0 - smoothstep(0.02, 0.25, trap.y)) * pow(1.0 - max(dot(-rd, n), 0.0), 2.5);
        if (reflW > 0.04) {
            vec3 rDir = reflect(rd, n);
            vec3 reflRad = min(envSky(rDir, sunBase), vec3(1.85));
            if (uFastLive == 0) {
                float rT = 0.0;
                if (raymarchFast(p + n * 0.005, rDir, 6.5, pxCone * 2.5, 64, 2, 0.52, rT)) {
                    vec3 rp = p + n * 0.005 + rDir * rT;
                    vec3 rn = calcNormal(rp, rT);
                    vec4 rTrap = evalTrapRel(rp);
                    reflRad = min(shadeSurface(rp, rn, rDir, rTrap, sunDir, rT, 3, 14, 4.0), vec3(2.0));
                }
            }
            col = mix(col, reflRad, reflW);
        }

        float fog = 1.0 - exp(-0.0026 * tHit * tHit);
        col = mix(col, skyCol * 0.65 + vec3(0.08, 0.06, 0.04), clamp(fog, 0.0, 0.58));
    }

    if (uFastLive == 0) {
        float godLight = 0.0;
        float maxVolT = min(fogDist, 8.0);
        for (int g = 0; g < 2; g++) {
            float gt = maxVolT * (0.33 + 0.34 * float(g));
            vec3 gp = ro + rd * gt;
            if (deFastRel(gp) > 0.04) godLight += traceShadow(gp, sunBase, 4.0, 14);
        }
        godLight *= 0.5;
        float phase = 0.35 + 0.65 * pow(max(dot(rd, sunBase), 0.0), 4.0);
        col += vec3(0.95, 0.68, 0.36) * godLight * phase * min(maxVolT * 0.022, 0.10);
    } else {
        float sunAmt = max(dot(rd, sunBase), 0.0);
        col += vec3(0.95, 0.65, 0.32) * pow(sunAmt, 6.0) * 0.08;
    }

    FragColor = vec4(col, 1.0);
}
)GLSL";

} // namespace mb
