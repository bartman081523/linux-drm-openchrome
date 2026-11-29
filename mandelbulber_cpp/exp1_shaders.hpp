#pragma once

namespace mb {

inline const char *kQuadVert = R"GLSL(#version 330 core
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUV;
out vec2 vUV;
void main() {
    vUV = aUV;
    gl_Position = vec4(aPos, 0.0, 1.0);
}
)GLSL";

// Experiment 1: Faithful Mandelbulber-3D Power-8 Mandelbulb Path/Ray-Tracer
// Features:
//  - Trig-free Complex-Squaring Power-8 Mandelbulb DE (10 iterations) + 4-step Binary Search Refinement
//  - Cone-Radius Adaptive Smooth Normals (zero subpixel sparkle!)
//  - Thin-Lens Physical Depth of Field (DOF)
//  - Monte-Carlo Cosine-Weighted Hemisphere GI/AO + Area-Light Soft Shadows + Glossy Reflections
//  - Progressive RGBA32F Additive Accumulation
inline const char *kExp1MandelbulbFrag = R"GLSL(#version 330 core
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

// Hash & Low-Discrepancy R2 / Cranley-Patterson Rotation per pixel + sample
vec2 hash22(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * vec3(0.1031, 0.1030, 0.0973));
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.xx + p3.yz) * p3.zy);
}

vec2 sampleSeq(vec2 pixCoord, float sIdx, float salt) {
    vec2 bn = hash22(pixCoord + vec2(sIdx * 17.31, salt * 41.7));
    // Golden-ratio R2 low-discrepancy + blue-noise scramble
    vec2 r2 = fract(vec2(0.754877666, 0.569840291) * (sIdx + 1.0) + bn);
    return r2;
}

vec3 sampleHemisphereCosine(vec3 n, vec2 u) {
    float r = sqrt(u.x);
    float theta = 6.283185307 * u.y;
    vec3 tangent = normalize(cross(abs(n.y) < 0.999 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0), n));
    vec3 bitangent = cross(n, tangent);
    float x = r * cos(theta);
    float y = r * sin(theta);
    float z = sqrt(max(0.0, 1.0 - u.x));
    return normalize(tangent * x + bitangent * y + n * z);
}

// Power-8 Mandelbulb DE via exact 3x complex squaring + continuous trap vector
float deMandelbulb(vec3 pos, out vec4 trap) {
    vec3 z = pos;
    float dr = 1.0;
    float r = 0.0;
    trap = vec4(1e5);

    for (int i = 0; i < 10; i++) {
        float r2 = dot(z, z);
        r = sqrt(r2);
        trap.x = min(trap.x, abs(z.x));
        trap.y = min(trap.y, abs(z.y));
        trap.z = min(trap.z, abs(z.z));
        trap.w = min(trap.w, r2);
        if (r2 > 16.0) break;

        float r4 = r2 * r2;
        float r7 = r4 * r2 * r;
        float r8 = r4 * r4;
        dr = r7 * 8.0 * dr + 1.0;

        float rho = sqrt(max(z.x * z.x + z.z * z.z, 1e-10));
        vec2 th = vec2(z.y, rho) / max(r, 1e-7);
        th = vec2(th.x * th.x - th.y * th.y, 2.0 * th.x * th.y);
        th = vec2(th.x * th.x - th.y * th.y, 2.0 * th.x * th.y);
        th = vec2(th.x * th.x - th.y * th.y, 2.0 * th.x * th.y);

        vec2 ph = vec2(z.x, z.z) / rho;
        ph = vec2(ph.x * ph.x - ph.y * ph.y, 2.0 * ph.x * ph.y);
        ph = vec2(ph.x * ph.x - ph.y * ph.y, 2.0 * ph.x * ph.y);
        ph = vec2(ph.x * ph.x - ph.y * ph.y, 2.0 * ph.x * ph.y);

        z = r8 * vec3(th.y * ph.x, th.x, th.y * ph.y) + pos;
    }
    return 0.5 * log(max(r, 1e-5)) * r / max(dr, 1e-5);
}

float mapScalar(vec3 p) {
    vec4 tr;
    return deMandelbulb(p, tr);
}

// Smooth cone-aware normal eliminates micro-speckle
vec3 calcNormal(vec3 p, float tDist) {
    float eps = max(0.00018, 0.00055 * tDist);
    const vec2 k = vec2(1.0, -1.0);
    return normalize(
        k.xyy * mapScalar(p + k.xyy * eps) +
        k.yyx * mapScalar(p + k.yyx * eps) +
        k.yxy * mapScalar(p + k.yxy * eps) +
        k.xxx * mapScalar(p + k.xxx * eps)
    );
}

float traceShadow(vec3 ro, vec3 rd, float maxT) {
    float res = 1.0;
    float t = 0.004;
    for (int i = 0; i < 40; i++) {
        float h = mapScalar(ro + rd * t);
        if (h < 0.00025) return 0.0;
        res = min(res, 14.0 * h / t);
        t += clamp(h, 0.002, 0.15);
        if (t > maxT) break;
    }
    return clamp(res, 0.0, 1.0);
}

// 1-bounce raymarch for glossy reflections or sky-GI bounce
vec3 envSky(vec3 rd, vec3 sunDir) {
    float y = clamp(rd.y * 0.5 + 0.5, 0.0, 1.0);
    vec3 sky = mix(vec3(0.035, 0.055, 0.095), vec3(0.14, 0.25, 0.44), y);
    float sunAmt = max(dot(rd, sunDir), 0.0);
    sky += vec3(3.2, 2.3, 1.4) * pow(sunAmt, 42.0);
    sky += vec3(0.65, 0.42, 0.22) * pow(sunAmt, 4.0);
    return sky;
}

bool raymarchBulb(vec3 ro, vec3 rd, float minT, float maxT, float pxCone, out float outT, out vec4 outTrap, out float minRayDist) {
    // Bounding sphere radius 1.45 acceleration
    float b = dot(ro, rd);
    float c = dot(ro, ro) - 1.48 * 1.48;
    float disc = b * b - c;
    if (disc < 0.0) { minRayDist = 1.0; return false; }
    float sq = sqrt(disc);
    float tStart = max(minT, -b - sq);
    float tEnd = min(maxT, -b + sq);
    if (tStart > tEnd) { minRayDist = 1.0; return false; }

    float t = tStart;
    float prevT = t;
    minRayDist = 1e5;
    for (int i = 0; i < 110; i++) {
        vec3 p = ro + rd * t;
        vec4 tr;
        float d = deMandelbulb(p, tr);
        minRayDist = min(minRayDist, d);
        float thresh = max(0.00012, pxCone * t * 0.45);
        if (d < thresh) {
            // 4-step binary refinement for razor-sharp, aliasing-free surface intersection!
            float lo = prevT, hi = t;
            for (int k = 0; k < 4; k++) {
                float mid = 0.5 * (lo + hi);
                vec4 mTr;
                float md = deMandelbulb(ro + rd * mid, mTr);
                if (md < thresh) { hi = mid; tr = mTr; }
                else lo = mid;
            }
            outT = hi;
            outTrap = tr;
            return true;
        }
        prevT = t;
        t += d * 0.78;
        if (t > tEnd) break;
    }
    return false;
}

void main() {
    vec2 pixCoord = gl_FragCoord.xy;
    vec2 jitter = sampleSeq(pixCoord, uSampleIdx, 1.0) - 0.5;
    vec2 lensRnd = sampleSeq(pixCoord, uSampleIdx, 2.0);
    vec2 sunRnd = sampleSeq(pixCoord, uSampleIdx, 3.0);
    vec2 giRnd = sampleSeq(pixCoord, uSampleIdx, 4.0);
    vec2 reflRnd = sampleSeq(pixCoord, uSampleIdx, 5.0);

    vec2 subUV = ((pixCoord + jitter) - 0.5 * uRes) / uRes.y;
    vec3 rdPinhole = normalize(subUV.x * uCamRight + subUV.y * uCamUp + uFov * uCamFwd);

    // Thin-Lens Physical Depth of Field
    float rLens = sqrt(lensRnd.x) * uAperture;
    float aLens = 6.283185307 * lensRnd.y;
    vec3 lensOffset = uCamRight * (cos(aLens) * rLens) + uCamUp * (sin(aLens) * rLens);
    vec3 focusPt = uCamPos + rdPinhole * uFocusDist;
    vec3 ro = uCamPos + lensOffset;
    vec3 rd = normalize(focusPt - ro);

    // Key Sun Area Light (soft cone around sunDir for real soft shadows!)
    vec3 sunBase = normalize(vec3(0.65, 0.72, -0.45));
    vec3 sunPerp1 = normalize(cross(sunBase, vec3(0.0, 1.0, 0.0)));
    vec3 sunPerp2 = cross(sunBase, sunPerp1);
    float sr = sqrt(sunRnd.x) * 0.075;
    float sa = 6.283185307 * sunRnd.y;
    vec3 sunDir = normalize(sunBase + sunPerp1 * (cos(sa) * sr) + sunPerp2 * (sin(sa) * sr));

    float pxCone = 1.0 / (uRes.y * uFov);
    float tHit = 0.0, minDist = 0.0;
    vec4 trap = vec4(0.0);
    bool hit = raymarchBulb(ro, rd, 0.01, 10.0, pxCone, tHit, trap, minDist);

    vec3 col = envSky(rd, sunBase);
    // Subtle atmospheric scatter rim right around the Mandelbulb silhouette
    col += vec3(0.18, 0.36, 0.65) * exp(-minDist * 14.0) * 0.18;

    if (hit) {
        vec3 p = ro + rd * tHit;
        vec3 n = calcNormal(p, tHit);

        // Smooth continuous Mandelbulber Palette: Pearl-Ivory Stone + Deep Bronze/Gold + Turquoise Core Trap
        float tCore = clamp(sqrt(trap.w) * 1.15, 0.0, 1.0);
        float tRibs = clamp(trap.y * 2.4, 0.0, 1.0);
        vec3 ivory = vec3(0.76, 0.72, 0.68);
        vec3 bronze = vec3(0.85, 0.56, 0.24);
        vec3 deepTeal = vec3(0.06, 0.38, 0.44);
        vec3 albedo = mix(deepTeal, ivory, smoothstep(0.18, 0.68, tCore));
        albedo = mix(albedo, bronze, smoothstep(0.15, 0.55, tRibs) * 0.62);
        float metallic = smoothstep(0.28, 0.65, tRibs) * 0.45;

        // 1. Direct Area Sun Light with Soft Shadow Ray
        float nDotL = max(dot(n, sunDir), 0.0);
        float sh = (nDotL > 0.001) ? traceShadow(p + n * 0.0018, sunDir, 2.8) : 0.0;
        vec3 sunRad = vec3(3.1, 2.55, 2.05) * nDotL * sh;

        // 2. Monte-Carlo 1-Ray Cosine-Hemisphere GI/AO Bounce (converges noise-free across samples!)
        vec3 giDir = sampleHemisphereCosine(n, giRnd);
        float giHitT = 0.0, giMinD = 0.0;
        vec4 giTrap;
        bool giBlocked = raymarchBulb(p + n * 0.002, giDir, 0.002, 1.4, pxCone * 4.0, giHitT, giTrap, giMinD);
        vec3 giLight = giBlocked ? (bronze * 0.22 * clamp(giHitT * 2.5, 0.0, 1.0)) : envSky(giDir, sunBase);

        // 3. Glossy Fresnel + Secondary Reflection Ray
        float fres = mix(0.04, 0.90, pow(1.0 - max(dot(-rd, n), 0.0), 4.5));
        vec3 rDir = reflect(rd, n);
        // Micro-roughness jitter on glossy reflection
        vec3 rJit = sampleHemisphereCosine(rDir, reflRnd);
        rDir = normalize(mix(rDir, rJit, 0.06));
        float rHitT = 0.0, rMinD = 0.0;
        vec4 rTrap;
        bool rHit = raymarchBulb(p + n * 0.002, rDir, 0.002, 2.2, pxCone * 3.0, rHitT, rTrap, rMinD);
        vec3 reflCol = rHit ? (mix(bronze, ivory, 0.4) * 0.35) : envSky(rDir, sunBase);

        vec3 diffuse = albedo * (1.0 - metallic) * (sunRad / 3.14159 + giLight * 0.65);
        vec3 specTint = mix(vec3(1.0), bronze, metallic);
        vec3 specular = specTint * reflCol * (fres + metallic * 0.45);
        col = diffuse + specular;
    }

    FragColor = vec4(col, 1.0);
}
)GLSL";

inline const char *kResolveFrag = R"GLSL(#version 330 core
in vec2 vUV;
out vec4 FragColor;
uniform sampler2D uAccumTex;

vec3 aces(vec3 x) {
    return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0);
}

void main() {
    vec4 acc = texture(uAccumTex, vUV);
    vec3 col = acc.rgb / max(acc.a, 1.0);
    vec2 ctr = vUV - 0.5;
    float vig = 1.0 - dot(ctr, ctr) * 0.45;
    col = aces(col * vig * 0.95);
    col = pow(col, vec3(1.0 / 2.2));
    FragColor = vec4(col, 1.0);
}
)GLSL";

} // namespace mb
