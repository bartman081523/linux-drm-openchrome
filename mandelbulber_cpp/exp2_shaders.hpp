#pragma once

namespace mb {

// Experiment 2: Mandelbulber-2 Style Hybrid Architecture Shader
// Formula Hybridization: Tglad Amazing Box + Sphere Fold + Menger Sponge Stepped Cutouts!
// Lighting:
//  - Deterministic 5-tap Multi-Scale Ambient Occlusion (zero Monte-Carlo shadow grain!)
//  - Area-Light Soft Shadows + Binary Search Hit Refinement
//  - Real Raytraced Glossy Reflections on Burnished Gold & Obsidian
//  - Volumetric God-Rays (jittered ray-march light shafts through temple arches)
//  - Thin-Lens Physical DOF + Subpixel R2 AA Accumulation
inline const char *kExp2HybridFrag = R"GLSL(#version 330 core
in vec2 vUV;
out vec4 FragColor;

uniform vec2 uRes;
uniform vec3 uCamPos;
uniform vec3 uCamFwd;
uniform vec3 uCamRight;
uniform vec3 uCamUp;
uniform float uFov;
uniform float uFocusDist;
uniform float uAperture;
uniform float uSampleIdx;
uniform float uTime;

vec2 hash22(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * vec3(0.1031, 0.1030, 0.0973));
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.xx + p3.yz) * p3.zy);
}

vec2 sampleSeq(vec2 pixCoord, float sIdx, float salt) {
    vec2 bn = hash22(pixCoord + vec2(sIdx * 19.73, salt * 37.1));
    return fract(vec2(0.754877666, 0.569840291) * (sIdx + 1.0) + bn);
}

// Hybrid Mandelbulber DE: Amazing Box (Tglad) interleaved with Menger Sponge Folds!
// Produces towering stepped Aztec temples, monolithic arches, domes, and deep chasms.
float deHybridTemple(vec3 pos, out vec4 trap) {
    // 3D Domain Folding on a generous 18-unit space creates expansive temple cities without tunnel repetition
    vec3 c = pos;
    vec3 z = pos;
    float dr = 1.0;
    trap = vec4(1e5);

    const float boxScale = -1.72;
    const float minR2 = 0.32;
    const float fixedR2 = 1.02;
    const vec3 foldLim = vec3(1.04, 0.96, 1.04);
    const vec3 mengerOff = vec3(1.12, 0.98, 0.58);

    for (int i = 0; i < 11; i++) {
        // Slot A: Amazing Box (Box Fold + Sphere Fold)
        z = clamp(z, -foldLim, foldLim) * 2.0 - z;
        float r2 = dot(z, z);
        if (r2 < minR2) {
            float m = fixedR2 / minR2;
            z *= m; dr *= m;
        } else if (r2 < fixedR2) {
            float m = fixedR2 / r2;
            z *= m; dr *= m;
        }

        // Slot B: Menger Sponge Stepped Cutout (every 3rd iteration carves razor-sharp Aztec steps!)
        if (i == 1 || i == 4 || i == 7) {
            z = abs(z);
            if (z.x < z.y) z.xy = z.yx;
            if (z.x < z.z) z.xz = z.zx;
            if (z.y < z.z) z.yz = z.zy;
            float ms = 2.55;
            z = z * ms - mengerOff * (ms - 1.0);
            if (z.z < -0.5 * mengerOff.z * (ms - 1.0)) {
                z.z += mengerOff.z * (ms - 1.0);
            }
            dr *= ms;
        } else {
            z = z * boxScale + c;
            dr = dr * abs(boxScale) + 1.0;
        }

        trap.x = min(trap.x, dot(z, z));
        trap.y = min(trap.y, abs(z.x - z.y));
        trap.z = min(trap.z, abs(z.z));
        trap.w = min(trap.w, length(z.xy));

        if (dot(z, z) > 144.0) break;
    }

    return (length(z) - 0.35) / max(dr, 1e-5);
}

float mapScalar(vec3 p) {
    vec4 tr;
    return deHybridTemple(p, tr);
}

vec3 calcNormal(vec3 p, float tDist) {
    float eps = max(0.00045, 0.00085 * tDist);
    const vec2 k = vec2(1.0, -1.0);
    return normalize(
        k.xyy * mapScalar(p + k.xyy * eps) +
        k.yyx * mapScalar(p + k.yyx * eps) +
        k.yxy * mapScalar(p + k.yxy * eps) +
        k.xxx * mapScalar(p + k.xxx * eps)
    );
}

// 5-Tap Multi-Scale Deterministic Ambient Occlusion (zero Monte-Carlo noise!)
float calcAO(vec3 pos, vec3 nor, float tDist) {
    float baseH = clamp(0.015 + 0.025 * tDist, 0.015, 0.18);
    float occ = 0.0;
    float w = 0.55;
    float h = baseH;
    for (int i = 0; i < 5; i++) {
        float d = mapScalar(pos + nor * h);
        occ += clamp((h - d) / h, 0.0, 1.0) * w;
        h *= 2.05;
        w *= 0.52;
    }
    return clamp(1.0 - 1.15 * occ, 0.05, 1.0);
}

float traceShadow(vec3 ro, vec3 rd, float maxT) {
    float res = 1.0;
    float t = 0.008;
    for (int i = 0; i < 36; i++) {
        float h = mapScalar(ro + rd * t);
        if (h < 0.0004) return 0.0;
        res = min(res, 10.0 * h / t);
        t += clamp(h, 0.005, 0.30);
        if (t > maxT) break;
    }
    return clamp(res, 0.0, 1.0);
}

vec3 envSky(vec3 rd, vec3 sunDir) {
    float y = clamp(rd.y * 0.5 + 0.5, 0.0, 1.0);
    vec3 horizon = vec3(0.18, 0.22, 0.30);
    vec3 zenith = vec3(0.03, 0.06, 0.14);
    vec3 sky = mix(horizon, zenith, pow(y, 0.65));
    float sunAmt = max(dot(rd, sunDir), 0.0);
    sky += vec3(3.8, 2.4, 1.2) * pow(sunAmt, 48.0);
    sky += vec3(0.75, 0.45, 0.20) * pow(sunAmt, 5.0);
    return sky;
}

bool raymarchHybrid(vec3 ro, vec3 rd, float maxT, float pxCone, out float outT, out vec4 outTrap) {
    float t = 0.015;
    float prevT = t;
    for (int i = 0; i < 105; i++) {
        vec3 p = ro + rd * t;
        vec4 tr;
        float d = deHybridTemple(p, tr);
        float thresh = max(0.00025, pxCone * t * 0.55);
        if (d < thresh) {
            float lo = prevT, hi = t;
            for (int k = 0; k < 4; k++) {
                float mid = 0.5 * (lo + hi);
                vec4 mTr;
                if (deHybridTemple(ro + rd * mid, mTr) < thresh) { hi = mid; tr = mTr; }
                else lo = mid;
            }
            outT = hi;
            outTrap = tr;
            return true;
        }
        prevT = t;
        t += d * 0.52;
        if (t > maxT) break;
    }
    return false;
}

vec3 shadeSurface(vec3 p, vec3 n, vec3 rd, vec4 trap, vec3 sunDir, vec3 sunBase, float tHit, float pxCone) {
    float ao = calcAO(p, n, tHit);
    float nDotL = max(dot(n, sunDir), 0.0);
    float sh = (nDotL > 0.001) ? traceShadow(p + n * 0.003, sunDir, 6.0) : 0.0;

    // Grounded Aztec Stone, Obsidian & Burnished Gold Palette from Hybrid Orbit Traps
    vec3 obsidian = vec3(0.05, 0.06, 0.08);
    vec3 sandstone = vec3(0.56, 0.45, 0.34);
    vec3 gold = vec3(0.92, 0.65, 0.22);
    vec3 jade = vec3(0.08, 0.58, 0.54);

    float trapStone = smoothstep(0.15, 0.95, trap.w * 0.6);
    float trapGold = smoothstep(0.02, 0.22, trap.y);
    float trapJade = exp(-trap.z * 9.0) * 0.55;

    vec3 albedo = mix(obsidian, sandstone, trapStone);
    albedo = mix(albedo, gold, (1.0 - trapGold) * 0.68);
    albedo = mix(albedo, jade, trapJade * 0.45);
    float metallic = mix(0.08, 0.72, (1.0 - trapGold));

    vec3 direct = vec3(2.05, 1.68, 1.25) * nDotL * sh;
    vec3 skyAmb = mix(vec3(0.06, 0.10, 0.19), vec3(0.20, 0.32, 0.50), clamp(n.y * 0.5 + 0.5, 0.0, 1.0)) * 0.85;
    vec3 bounceWarm = vec3(0.28, 0.16, 0.06) * clamp(-n.y, 0.0, 1.0) * 0.40;

    vec3 halfV = normalize(sunDir - rd);
    float spec = pow(max(dot(n, halfV), 0.0), 48.0) * sh;
    float fres = mix(0.04, 0.80, pow(1.0 - max(dot(-rd, n), 0.0), 4.0));

    vec3 col = albedo * (1.0 - metallic * 0.55) * (direct + skyAmb + bounceWarm) * ao;
    col += mix(vec3(1.0), gold, metallic) * spec * 1.15 * ao;
    col += gold * fres * 0.14 * ao;
    return col;
}

void main() {
    vec2 pixCoord = gl_FragCoord.xy;
    vec2 jitter = sampleSeq(pixCoord, uSampleIdx, 1.0) - 0.5;
    vec2 lensRnd = sampleSeq(pixCoord, uSampleIdx, 2.0);
    vec2 sunRnd = sampleSeq(pixCoord, uSampleIdx, 3.0);
    vec2 godRnd = sampleSeq(pixCoord, uSampleIdx, 4.0);

    vec2 subUV = ((pixCoord + jitter) - 0.5 * uRes) / uRes.y;
    vec3 rdPinhole = normalize(subUV.x * uCamRight + subUV.y * uCamUp + uFov * uCamFwd);

    // Thin-Lens Physical DOF
    float rLens = sqrt(lensRnd.x) * uAperture;
    float aLens = 6.283185307 * lensRnd.y;
    vec3 lensOffset = uCamRight * (cos(aLens) * rLens) + uCamUp * (sin(aLens) * rLens);
    vec3 focusPt = uCamPos + rdPinhole * uFocusDist;
    vec3 ro = uCamPos + lensOffset;
    vec3 rd = normalize(focusPt - ro);

    // Warm Golden Temple Sun
    vec3 sunBase = normalize(vec3(0.55, 0.68, 0.48));
    vec3 s1 = normalize(cross(sunBase, vec3(0.0, 1.0, 0.0)));
    vec3 s2 = cross(sunBase, s1);
    float sr = sqrt(sunRnd.x) * 0.055;
    float sa = 6.283185307 * sunRnd.y;
    vec3 sunDir = normalize(sunBase + s1 * (cos(sa) * sr) + s2 * (sin(sa) * sr));

    float pxCone = 1.0 / (uRes.y * uFov);
    float tHit = 0.0;
    vec4 trap = vec4(0.0);
    bool hit = raymarchHybrid(ro, rd, 22.0, pxCone, tHit, trap);

    vec3 skyCol = envSky(rd, sunBase);
    vec3 col = skyCol;
    float fogDist = hit ? tHit : 18.0;

    if (hit) {
        vec3 p = ro + rd * tHit;
        vec3 n = calcNormal(p, tHit);
        col = shadeSurface(p, n, rd, trap, sunDir, sunBase, tHit, pxCone);

        // 1-Bounce Raytraced Specular Reflection (sharp mirror sheen on gold/obsidian!)
        float reflW = mix(0.08, 0.42, 1.0 - smoothstep(0.02, 0.25, trap.y)) * pow(1.0 - max(dot(-rd, n), 0.0), 2.5);
        if (reflW > 0.04) {
            vec3 rDir = reflect(rd, n);
            float rT = 0.0;
            vec4 rTrap;
            vec3 reflRad = envSky(rDir, sunBase);
            if (raymarchHybrid(p + n * 0.004, rDir, 8.0, pxCone * 2.0, rT, rTrap)) {
                vec3 rp = p + n * 0.004 + rDir * rT;
                vec3 rn = calcNormal(rp, rT);
                reflRad = shadeSurface(rp, rn, rDir, rTrap, sunDir, sunBase, rT, pxCone * 2.0);
            }
            col = mix(col, reflRad, reflW);
        }

        // Exponential Aerial Perspective Fog separates temple layers cleanly
        float fog = 1.0 - exp(-0.011 * tHit * tHit);
        col = mix(col, skyCol * 0.85 + vec3(0.18, 0.14, 0.10), clamp(fog, 0.0, 0.92));
    }

    // 8-Tap Stratified Volumetric God-Rays through temple pillars!
    float godLight = 0.0;
    float maxVolT = min(fogDist, 9.0);
    for (int g = 0; g < 8; g++) {
        float gt = maxVolT * (float(g) + godRnd.x) * 0.125;
        vec3 gp = ro + rd * gt;
        if (mapScalar(gp) > 0.04) {
            godLight += traceShadow(gp, sunBase, 5.0);
        }
    }
    godLight *= 0.125;
    float phase = 0.35 + 0.65 * pow(max(dot(rd, sunBase), 0.0), 4.0);
    col += vec3(0.88, 0.65, 0.36) * godLight * phase * min(maxVolT * 0.035, 0.18);

    FragColor = vec4(col, 1.0);
}
)GLSL";

} // namespace mb
