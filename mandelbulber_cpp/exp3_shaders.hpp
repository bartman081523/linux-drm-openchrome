#pragma once

namespace mb {

// Experiment 3: Deep-Zoom & Free-Flight Mandelbulber Hybrid Inca/Aztec Universe
// Improvements over Exp 2:
//  - Dynamic Formula Evolution (foldLim + Menger shift + twist + world zoom scaling)
//  - Firefly Clamp on glossy reflections (zero white speckles in shadow areas!)
//  - Fast 2-tap Volumetric Light + Screen-Space Sun Haze (~4x faster on Intel Cherryview)
//  - Supports clean Audio-Reactive uniforms (zero-valued in silent mode, driven in Exp 4!)
inline const char *kExp3InkaFlightFrag = R"GLSL(#version 330 core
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

uniform vec3 uFoldLim;
uniform vec3 uMengerOff;
uniform float uBoxScale;
uniform float uTwist;
uniform float uZoomScale; // 1.0 .. 4.5x continuous zoom scale
uniform float uAudioBass;
uniform float uAudioKick;
uniform float uAudioHigh;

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

float deInkaFlight(vec3 worldPos, out vec4 trap) {
    vec3 c = worldPos / uZoomScale;
    vec3 z = c;
    float dr = 1.0;
    trap = vec4(1e5);

    const float minR2 = 0.30;
    const float fixedR2 = 1.02;
    mat2 rm = rot2(uTwist);

    for (int i = 0; i < 11; i++) {
        z = clamp(z, -uFoldLim, uFoldLim) * 2.0 - z;
        float r2 = dot(z, z);
        if (r2 < minR2) {
            float m = fixedR2 / minR2;
            z *= m; dr *= m;
        } else if (r2 < fixedR2) {
            float m = fixedR2 / r2;
            z *= m; dr *= m;
        }

        if (i == 1 || i == 4 || i == 7) {
            z = abs(z);
            if (z.x < z.y) z.xy = z.yx;
            if (z.x < z.z) z.xz = z.zx;
            if (z.y < z.z) z.yz = z.zy;
            float ms = 2.55;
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

        trap.x = min(trap.x, dot(z, z));
        trap.y = min(trap.y, abs(z.x - z.y));
        trap.z = min(trap.z, abs(z.z));
        trap.w = min(trap.w, length(z.xy));

        if (dot(z, z) > 144.0) break;
    }

    return ((length(z) - 0.35) / max(dr, 1e-5)) * uZoomScale;
}

float mapScalar(vec3 p) {
    vec4 tr;
    return deInkaFlight(p, tr);
}

vec3 calcNormal(vec3 p, float tDist) {
    float eps = max(0.00038, 0.00075 * tDist);
    const vec2 k = vec2(1.0, -1.0);
    return normalize(
        k.xyy * mapScalar(p + k.xyy * eps) +
        k.yyx * mapScalar(p + k.yyx * eps) +
        k.yxy * mapScalar(p + k.yxy * eps) +
        k.xxx * mapScalar(p + k.xxx * eps)
    );
}

float calcAO(vec3 pos, vec3 nor, float tDist) {
    float baseH = clamp(0.015 + 0.025 * tDist, 0.015, 0.22);
    float occ = 0.0;
    float w = 0.55;
    float h = baseH;
    for (int i = 0; i < 4; i++) {
        float d = mapScalar(pos + nor * h);
        occ += clamp((h - d) / h, 0.0, 1.0) * w;
        h *= 2.15;
        w *= 0.52;
    }
    return clamp(1.0 - 1.12 * occ, 0.05, 1.0);
}

float traceShadow(vec3 ro, vec3 rd, float maxT) {
    float res = 1.0;
    float t = 0.01;
    for (int i = 0; i < 28; i++) {
        float h = mapScalar(ro + rd * t);
        if (h < 0.00045) return 0.0;
        res = min(res, 9.0 * h / t);
        t += clamp(h, 0.008, 0.35);
        if (t > maxT) break;
    }
    return clamp(res, 0.0, 1.0);
}

vec3 envSky(vec3 rd, vec3 sunDir) {
    float y = clamp(rd.y * 0.5 + 0.5, 0.0, 1.0);
    vec3 horizon = vec3(0.18, 0.20, 0.28);
    vec3 zenith = vec3(0.025, 0.055, 0.13);
    vec3 sky = mix(horizon, zenith, pow(y, 0.65));
    float sunAmt = max(dot(rd, sunDir), 0.0);
    sky += vec3(3.4, 2.2, 1.1) * pow(sunAmt, 44.0);
    sky += vec3(0.75, 0.42, 0.16) * pow(sunAmt, 5.0);
    return sky;
}

bool raymarch(vec3 ro, vec3 rd, float maxT, float pxCone, out float outT, out vec4 outTrap) {
    float t = 0.015;
    float prevT = t;
    for (int i = 0; i < 96; i++) {
        vec3 p = ro + rd * t;
        vec4 tr;
        float d = deInkaFlight(p, tr);
        float thresh = max(0.00028, pxCone * t * 0.55);
        if (d < thresh) {
            float lo = prevT, hi = t;
            for (int k = 0; k < 4; k++) {
                float mid = 0.5 * (lo + hi);
                vec4 mTr;
                if (deInkaFlight(ro + rd * mid, mTr) < thresh) { hi = mid; tr = mTr; }
                else lo = mid;
            }
            outT = hi;
            outTrap = tr;
            return true;
        }
        prevT = t;
        t += d * 0.54;
        if (t > maxT) break;
    }
    return false;
}

vec3 shadeSurface(vec3 p, vec3 n, vec3 rd, vec4 trap, vec3 sunDir, vec3 sunBase, float tHit) {
    float ao = calcAO(p, n, tHit);
    float nDotL = max(dot(n, sunDir), 0.0);
    float sh = (nDotL > 0.001) ? traceShadow(p + n * 0.003, sunDir, 6.0) : 0.0;

    vec3 obsidian = vec3(0.045, 0.055, 0.08);
    vec3 sandstone = vec3(0.56, 0.44, 0.32);
    vec3 inkaGold = vec3(0.95, 0.66, 0.20);
    vec3 turquoise = vec3(0.06, 0.72, 0.68);

    float trapStone = smoothstep(0.16, 0.92, trap.w * 0.58);
    float trapGold = smoothstep(0.02, 0.20, trap.y);
    float trapJade = exp(-trap.z * 11.0);

    vec3 albedo = mix(obsidian, sandstone, trapStone);
    albedo = mix(albedo, inkaGold, (1.0 - trapGold) * 0.65);
    float metallic = mix(0.08, 0.72, (1.0 - trapGold));

    vec3 direct = vec3(2.05, 1.66, 1.22) * nDotL * sh;
    vec3 skyAmb = mix(vec3(0.06, 0.10, 0.19), vec3(0.20, 0.32, 0.50), clamp(n.y * 0.5 + 0.5, 0.0, 1.0)) * 0.85;
    vec3 bounceWarm = vec3(0.26, 0.15, 0.06) * clamp(-n.y, 0.0, 1.0) * 0.42;

    vec3 halfV = normalize(sunDir - rd);
    float spec = pow(max(dot(n, halfV), 0.0), 46.0) * sh;
    float fres = mix(0.04, 0.82, pow(1.0 - max(dot(-rd, n), 0.0), 4.0));

    vec3 col = albedo * (1.0 - metallic * 0.55) * (direct + skyAmb + bounceWarm) * ao;
    col += mix(vec3(1.0), inkaGold, metallic) * spec * 1.15 * ao;
    col += turquoise * trapJade * (0.28 + 0.65 * uAudioBass + 0.75 * uAudioKick) * (0.35 + 0.65 * ao);
    col += inkaGold * fres * 0.14 * ao;
    return col;
}

void main() {
    vec2 pixCoord = gl_FragCoord.xy;
    vec2 jitter = sampleSeq(pixCoord, uSampleIdx, 1.0) - 0.5;
    vec2 lensRnd = sampleSeq(pixCoord, uSampleIdx, 2.0);
    vec2 sunRnd = sampleSeq(pixCoord, uSampleIdx, 3.0);
    vec2 godRnd = sampleSeq(pixCoord, uSampleIdx, 4.0);

    vec2 subUV = ((pixCoord + jitter) - 0.5 * uRes) / uRes.y;
    float fovDyn = uFov - 0.05 * uAudioKick;
    vec3 rdPinhole = normalize(subUV.x * uCamRight + subUV.y * uCamUp + fovDyn * uCamFwd);

    float rLens = sqrt(lensRnd.x) * uAperture;
    float aLens = 6.283185307 * lensRnd.y;
    vec3 lensOffset = uCamRight * (cos(aLens) * rLens) + uCamUp * (sin(aLens) * rLens);
    vec3 focusPt = uCamPos + rdPinhole * uFocusDist;
    vec3 ro = uCamPos + lensOffset;
    vec3 rd = normalize(focusPt - ro);

    vec3 sunBase = normalize(vec3(0.55 * cos(uTime * 0.05), 0.70, 0.48 * sin(uTime * 0.05) + 0.35));
    vec3 s1 = normalize(cross(sunBase, vec3(0.0, 1.0, 0.0)));
    vec3 s2 = cross(sunBase, s1);
    float sr = sqrt(sunRnd.x) * 0.05;
    float sa = 6.283185307 * sunRnd.y;
    vec3 sunDir = normalize(sunBase + s1 * (cos(sa) * sr) + s2 * (sin(sa) * sr));

    float pxCone = 1.0 / (uRes.y * fovDyn);
    float tHit = 0.0;
    vec4 trap = vec4(0.0);
    bool hit = raymarch(ro, rd, 20.0, pxCone, tHit, trap);

    vec3 skyCol = envSky(rd, sunBase);
    vec3 col = skyCol;
    float fogDist = hit ? tHit : 16.0;

    if (hit) {
        vec3 p = ro + rd * tHit;
        vec3 n = calcNormal(p, tHit);
        col = shadeSurface(p, n, rd, trap, sunDir, sunBase, tHit);

        // Firefly-clamped specular reflection bounce
        float reflW = mix(0.06, 0.34, 1.0 - smoothstep(0.02, 0.25, trap.y)) * pow(1.0 - max(dot(-rd, n), 0.0), 2.5);
        if (reflW > 0.04) {
            vec3 rDir = reflect(rd, n);
            float rT = 0.0;
            vec4 rTrap;
            vec3 reflRad = min(envSky(rDir, sunBase), vec3(1.85));
            if (raymarch(p + n * 0.004, rDir, 6.5, pxCone * 2.5, rT, rTrap)) {
                vec3 rp = p + n * 0.004 + rDir * rT;
                vec3 rn = calcNormal(rp, rT);
                reflRad = min(shadeSurface(rp, rn, rDir, rTrap, sunDir, sunBase, rT), vec3(2.0));
            }
            col = mix(col, reflRad, reflW);
        }

        float fog = 1.0 - exp(-0.012 * tHit * tHit);
        col = mix(col, skyCol * 0.85 + vec3(0.16, 0.12, 0.08), clamp(fog, 0.0, 0.90));
    }

    // Fast 2-tap Volumetric Haze + Sun Scatter
    float godLight = 0.0;
    float maxVolT = min(fogDist, 8.0);
    for (int g = 0; g < 2; g++) {
        float gt = maxVolT * (float(g) + godRnd.x) * 0.5;
        vec3 gp = ro + rd * gt;
        if (mapScalar(gp) > 0.04) godLight += traceShadow(gp, sunBase, 4.0);
    }
    godLight *= 0.5;
    float phase = 0.35 + 0.65 * pow(max(dot(rd, sunBase), 0.0), 4.0);
    col += vec3(0.92, 0.66, 0.36) * godLight * phase * min(maxVolT * 0.028, 0.14);

    FragColor = vec4(col, 1.0);
}
)GLSL";

} // namespace mb
