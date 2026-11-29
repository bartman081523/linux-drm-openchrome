#include <GL/glew.h>
#include <GL/gl.h>
#include <GL/glx.h>
#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <pulse/error.h>
#include <pulse/simple.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "exp1_shaders.hpp"
#include "exp2_shaders.hpp"
#include "exp3_shaders.hpp"
#include "exp4_shaders.hpp"
#include "math3d.hpp"
#include "synth.hpp"

namespace {

GLuint compileStage(GLenum type, const char *src) {
    GLuint sh = glCreateShader(type);
    glShaderSource(sh, 1, &src, nullptr);
    glCompileShader(sh);
    GLint ok = 0;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        GLint len = 0;
        glGetShaderiv(sh, GL_INFO_LOG_LENGTH, &len);
        std::string info(static_cast<size_t>(std::max(1, len)), '\0');
        glGetShaderInfoLog(sh, len, nullptr, info.data());
        std::cerr << "Shader error:\n" << info << "\n";
        glDeleteShader(sh);
        return 0;
    }
    return sh;
}

GLuint buildProgram(const char *vSrc, const char *fSrc) {
    GLuint vs = compileStage(GL_VERTEX_SHADER, vSrc);
    GLuint fs = compileStage(GL_FRAGMENT_SHADER, fSrc);
    if (!vs || !fs) { if (vs) glDeleteShader(vs); if (fs) glDeleteShader(fs); return 0; }
    GLuint p = glCreateProgram();
    glAttachShader(p, vs);
    glAttachShader(p, fs);
    glLinkProgram(p);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        GLint len = 0;
        glGetProgramiv(p, GL_INFO_LOG_LENGTH, &len);
        std::string info(static_cast<size_t>(std::max(1, len)), '\0');
        glGetProgramInfoLog(p, len, nullptr, info.data());
        std::cerr << "Link error:\n" << info << "\n";
        glDeleteProgram(p);
        return 0;
    }
    return p;
}

void writePPM(const std::string &path, int w, int h, const std::vector<uint8_t> &rgbBottomUp) {
    FILE *fp = std::fopen(path.c_str(), "wb");
    if (!fp) return;
    std::fprintf(fp, "P6\n%d %d\n255\n", w, h);
    for (int y = h - 1; y >= 0; --y) {
        std::fwrite(&rgbBottomUp[static_cast<size_t>(y) * w * 3], 1, static_cast<size_t>(w) * 3, fp);
    }
    std::fclose(fp);
}

struct CameraRig {
    mb::Vec3 pos;
    mb::Vec3 fwd;
    mb::Vec3 right;
    mb::Vec3 up;
    float focusDist;
    double localScale = 1.0;
};

CameraRig makeOrbitCamera(double angleRad, double radius, double height, mb::Vec3 target) {
    CameraRig c;
    c.pos = {std::cos(angleRad) * radius, height, std::sin(angleRad) * radius};
    c.fwd = mb::normalize(target - c.pos);
    mb::Vec3 worldUp{0.0, 1.0, 0.0};
    c.right = mb::normalize(mb::cross(c.fwd, worldUp));
    c.up = mb::cross(c.right, c.fwd);
    c.focusDist = static_cast<float>(mb::length(target - c.pos) * 0.72);
    return c;
}

CameraRig makeExp2Camera(double u) {
    // Orbit cleanly outside/through the monumental outer courtyards of AmazingBox+Menger Hybrid
    CameraRig c;
    double a = u * 6.283185307;
    mb::Vec3 pos{
        std::cos(a) * 5.2,
        -1.6 + 1.1 * std::sin(a * 2.0),
        std::sin(a) * 5.2
    };
    // Safety repulsion if any outer spire passes near camera
    for (int k = 0; k < 6; ++k) {
        double d = mb::evalExp2HybridCPU(pos);
        if (d >= 0.45) break;
        pos = pos + mb::normalize(pos) * 0.55;
    }
    c.pos = pos;
    mb::Vec3 look{0.1 * std::sin(a), -0.1, 0.1 * std::cos(a)};
    c.fwd = mb::normalize(look - c.pos);
    mb::Vec3 worldUp{0.0, 1.0, 0.0};
    c.right = mb::normalize(mb::cross(c.fwd, worldUp));
    c.up = mb::cross(c.right, c.fwd);
    c.focusDist = static_cast<float>(mb::length(look - c.pos) * 0.72);
    return c;
}

bool writeWavPCM16(const std::string &path, const std::vector<float> &interleavedStereo, int sampleRate) {
    FILE *f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    const uint32_t numSamples = static_cast<uint32_t>(interleavedStereo.size());
    const uint32_t dataBytes = numSamples * sizeof(int16_t);
    const uint32_t riffSize = 36u + dataBytes;
    const uint16_t channels = 2;
    const uint16_t bitsPerSample = 16;
    const uint32_t byteRate = static_cast<uint32_t>(sampleRate) * channels * (bitsPerSample / 8);
    const uint16_t blockAlign = channels * (bitsPerSample / 8);
    auto u32 = [&](uint32_t v) { std::fwrite(&v, 4, 1, f); };
    auto u16 = [&](uint16_t v) { std::fwrite(&v, 2, 1, f); };

    std::fwrite("RIFF", 1, 4, f); u32(riffSize);
    std::fwrite("WAVE", 1, 4, f);
    std::fwrite("fmt ", 1, 4, f); u32(16); u16(1); u16(channels);
    u32(static_cast<uint32_t>(sampleRate)); u32(byteRate); u16(blockAlign); u16(bitsPerSample);
    std::fwrite("data", 1, 4, f); u32(dataBytes);

    std::vector<int16_t> pcm(numSamples);
    for (uint32_t i = 0; i < numSamples; ++i) {
        float clamped = std::clamp(interleavedStereo[i], -1.0f, 1.0f);
        pcm[i] = static_cast<int16_t>(clamped * 32767.0f);
    }
    std::fwrite(pcm.data(), sizeof(int16_t), pcm.size(), f);
    std::fclose(f);
    return true;
}

int runUnitTests() {
    int pass = 0, fail = 0;
    auto check = [&](bool cond, const char *name, const std::string &detail) {
        if (cond) { std::cout << "TEST_PASS " << name << " (" << detail << ")\n"; ++pass; }
        else      { std::cout << "TEST_FAIL " << name << " (" << detail << ")\n"; ++fail; }
    };

    // 1. AztecSynth signal generation + mute check
    {
        mb::AztecSynth s;
        std::vector<float> buf(4096 * 2, 0.0f);
        s.renderBlock(buf.data(), 4096, false);
        float peak = 0.0f;
        double sumSq = 0.0;
        bool finiteOk = true;
        for (float v : buf) {
            if (!std::isfinite(v)) finiteOk = false;
            peak = std::max(peak, std::fabs(v));
            sumSq += static_cast<double>(v) * v;
        }
        double rms = std::sqrt(sumSq / static_cast<double>(buf.size()));

        std::vector<float> muteBuf(512 * 2, 1.0f);
        s.renderBlock(muteBuf.data(), 512, true);
        float muteMax = 0.0f;
        for (float v : muteBuf) muteMax = std::max(muteMax, std::fabs(v));

        check(finiteOk && peak > 0.05f && rms > 0.01 && muteMax == 0.0f, "AztecSynthSignalAndMute",
              "peak=" + std::to_string(peak) + " rms=" + std::to_string(rms) + " muteMax=" + std::to_string(muteMax));
    }

    // 2. FFT spectral separation (140Hz low vs 9500Hz high)
    {
        mb::AztecSynth s;
        s.resetAnalysis();
        for (int i = 0; i < mb::kFftN; ++i) {
            float v = 0.8f * std::sin(2.0f * 3.14159265f * 140.0f * static_cast<float>(i) / mb::kSampleRate);
            s.pushAnalysisFrame(v, v);
        }
        s.updateFFT();
        mb::AudioBands lowB = s.getBands();

        s.resetAnalysis();
        for (int i = 0; i < mb::kFftN; ++i) {
            float v = 0.8f * std::sin(2.0f * 3.14159265f * 9500.0f * static_cast<float>(i) / mb::kSampleRate);
            s.pushAnalysisFrame(v, v);
        }
        s.updateFFT();
        mb::AudioBands highB = s.getBands();

        check(lowB.bass > lowB.high * 3.0f && highB.high > highB.bass * 3.0f, "FFTSubbandSeparation",
              "low(bass=" + std::to_string(lowB.bass) + ",high=" + std::to_string(lowB.high) +
              ") high(bass=" + std::to_string(highB.bass) + ",high=" + std::to_string(highB.high) + ")");
    }

    // 3. FractalFlightPilot deep recursive zoom & zero-wobble camera stability (1500 frames = 62.5s)
    {
        mb::FractalFlightPilot fp;
        double minRelDE = 1e9;
        double minScale = 1.0;
        double maxTurn = 0.0;
        int emptyViews = 0;
        for (int i = 0; i < 1500; ++i) {
            double ft = static_cast<double>(i) / 24.0;
            auto prm = mb::computeExp3Params(ft);
            fp.step(1.0 / 24.0, ft, prm);
            minRelDE = std::min(minRelDE, fp.lastDE);
            minScale = std::min(minScale, fp.localScale);
            if (i > 2) maxTurn = std::max(maxTurn, fp.lastTurnRate);
            // Verify fractal walls frame the viewport (center + 4 FOV corners)
            bool sawFractal = (fp.lastLookHitT > 0.0);
            if (!sawFractal) {
                mb::Vec3 r = mb::normalize(mb::cross(fp.fwd, mb::Vec3{0.0, 1.0, 0.0}));
                mb::Vec3 u = mb::cross(r, fp.fwd);
                const mb::Vec3 fovRays[8] = {
                    mb::normalize(fp.fwd + r * 0.42),
                    mb::normalize(fp.fwd - r * 0.42),
                    mb::normalize(fp.fwd + u * 0.25),
                    mb::normalize(fp.fwd - u * 0.25),
                    mb::normalize(fp.fwd + r * 0.36 + u * 0.20),
                    mb::normalize(fp.fwd - r * 0.36 + u * 0.20),
                    mb::normalize(fp.fwd + r * 0.36 - u * 0.20),
                    mb::normalize(fp.fwd - r * 0.36 - u * 0.20)
                };
                for (const auto &fr : fovRays) {
                    if (mb::marchRayCPU(fp.pos, fr, prm, fp.localScale, 20.0) > 0.0) { sawFractal = true; break; }
                }
            }
            if (!sawFractal) ++emptyViews;
        }
        // Strict GPU-matched FOV range (20.0 < maxDist=22.0): ZERO empty sky screens!
        check(minRelDE >= 0.18 && minScale < 0.008 && maxTurn < 0.35 && emptyViews == 0,
              "FractalDiveSmoothnessAndDepth",
              "minRelDE=" + std::to_string(minRelDE) + " minScale=" + std::to_string(minScale) +
              " maxTurn=" + std::to_string(maxTurn) + " emptyViews=" + std::to_string(emptyViews) + "/1500");
    }

    // 4. WAV PCM16 writer RIFF header & byte length verification
    {
        const std::string wavTmp = "/tmp/mb_test_wav_check.wav";
        std::vector<float> pcm(480 * 2, 0.25f);
        bool ok = writeWavPCM16(wavTmp, pcm, 48000);
        FILE *rf = ok ? std::fopen(wavTmp.c_str(), "rb") : nullptr;
        long sz = 0;
        char hdr[12]{};
        if (rf) {
            std::fread(hdr, 1, 12, rf);
            std::fseek(rf, 0, SEEK_END);
            sz = std::ftell(rf);
            std::fclose(rf);
        }
        std::remove(wavTmp.c_str());
        bool hdrOk = std::memcmp(hdr, "RIFF", 4) == 0 && std::memcmp(hdr + 8, "WAVE", 4) == 0;
        long expected = 44 + static_cast<long>(pcm.size() * sizeof(int16_t));
        check(ok && hdrOk && sz == expected, "WriteWavPCM16Format",
              "bytes=" + std::to_string(sz) + " expected=" + std::to_string(expected));
    }

    std::cout << "TOTAL PASS=" << pass << " FAIL=" << fail << "\n";
    return fail == 0 ? 0 : 1;
}

const char *shaderForExp(int expNum) {
    switch (expNum) {
        case 1: return mb::kExp1MandelbulbFrag;
        case 2: return mb::kExp2HybridFrag;
        case 3: return mb::kExp3InkaFlightFrag;
        default: return mb::kExp4FinaleFrag;
    }
}

std::string titleForExp(int expNum, bool paused, bool muted, int rw, int rh, double fps) {
    const char *names[] = {
        "",
        "Exp1: Power-8 Mandelbulb",
        "Exp2: AmazingBox+Menger Hybrid",
        "Exp3: Inka Universe Deep-Flight",
        "Exp4: Qorikancha Audio-Visual Finale"
    };
    std::string s = std::string("Mandelbulber C++ | ") + names[std::clamp(expNum, 1, 4)];
    s += " [" + std::to_string(rw) + "x" + std::to_string(rh) + " @ " + std::to_string(static_cast<int>(fps + 0.5)) + " FPS]";
    s += paused ? " PAUSED-HQ" : " LIVE";
    if (muted) s += " MUTED";
    s += " | [SPACE] Pause/HQ [1-4] Exp [Q] Res [M] Mute [R] Reset [ESC] Quit";
    return s;
}

void applyTraceUniforms(GLuint prog, int expNum, int rW, int rH, const CameraRig &cam, float tVal,
                        int fastLive, const mb::Exp3Params *prm3, const mb::AudioBands &bands) {
    const float hx = static_cast<float>(cam.pos.x);
    const float hy = static_cast<float>(cam.pos.y);
    const float hz = static_cast<float>(cam.pos.z);
    const float lx = static_cast<float>(cam.pos.x - static_cast<double>(hx));
    const float ly = static_cast<float>(cam.pos.y - static_cast<double>(hy));
    const float lz = static_cast<float>(cam.pos.z - static_cast<double>(hz));

    glUniform2f(glGetUniformLocation(prog, "uRes"), static_cast<float>(rW), static_cast<float>(rH));
    glUniform3f(glGetUniformLocation(prog, "uCamPos"), hx, hy, hz);
    glUniform3f(glGetUniformLocation(prog, "uCamFwd"), static_cast<float>(cam.fwd.x), static_cast<float>(cam.fwd.y), static_cast<float>(cam.fwd.z));
    glUniform3f(glGetUniformLocation(prog, "uCamRight"), static_cast<float>(cam.right.x), static_cast<float>(cam.right.y), static_cast<float>(cam.right.z));
    glUniform3f(glGetUniformLocation(prog, "uCamUp"), static_cast<float>(cam.up.x), static_cast<float>(cam.up.y), static_cast<float>(cam.up.z));
    glUniform1f(glGetUniformLocation(prog, "uFov"), 1.60f);
    glUniform1f(glGetUniformLocation(prog, "uFocusDist"), cam.focusDist);
    glUniform1f(glGetUniformLocation(prog, "uAperture"), (expNum >= 2) ? 0.0045f : 0.016f);
    glUniform1f(glGetUniformLocation(prog, "uTime"), tVal);

    if (expNum >= 3 && prm3) {
        glUniform3f(glGetUniformLocation(prog, "uFoldLim"), static_cast<float>(prm3->foldLim.x), static_cast<float>(prm3->foldLim.y), static_cast<float>(prm3->foldLim.z));
        glUniform3f(glGetUniformLocation(prog, "uMengerOff"), static_cast<float>(prm3->mengerOff.x), static_cast<float>(prm3->mengerOff.y), static_cast<float>(prm3->mengerOff.z));
        glUniform1f(glGetUniformLocation(prog, "uBoxScale"), static_cast<float>(prm3->boxScale));
        glUniform1f(glGetUniformLocation(prog, "uTwist"), static_cast<float>(prm3->twist));
        glUniform1f(glGetUniformLocation(prog, "uZoomScale"), static_cast<float>(prm3->zoomScale));
        glUniform1f(glGetUniformLocation(prog, "uAudioBass"), bands.bass);
        glUniform1f(glGetUniformLocation(prog, "uAudioKick"), bands.kick);
        glUniform1f(glGetUniformLocation(prog, "uAudioHigh"), bands.high);
    }
    if (expNum == 4) {
        glUniform3f(glGetUniformLocation(prog, "uCamPosLo"), lx, ly, lz);
        glUniform1f(glGetUniformLocation(prog, "uLocalScale"), static_cast<float>(cam.localScale));
        glUniform1f(glGetUniformLocation(prog, "uAudioMid"), 0.5f * (bands.lowMid + bands.highMid));
        glUniform1i(glGetUniformLocation(prog, "uFastLive"), fastLive);
    }
}

} // namespace

int main(int argc, char **argv) {
    int expNum = 4;
    int winW = 960;
    int winH = 540;
    std::string renderStillPath;
    std::string renderVideoPath;
    int targetSpp = 16;
    int videoFrames = 72;
    int benchFrames = 0;
    double camAngle = 0.65;
    double camRadius = 2.45;
    double camHeight = 0.62;
    bool probeExp2 = false;
    bool runTests = false;
    bool fastVideo = false;

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--exp" && i + 1 < argc) expNum = std::clamp(std::atoi(argv[++i]), 1, 4);
        else if (a == "--test") runTests = true;
        else if (a == "--probe-exp2") probeExp2 = true;
        else if (a == "--fast-video") fastVideo = true;
        else if (a == "--bench" && i + 1 < argc) benchFrames = std::clamp(std::atoi(argv[++i]), 5, 600);
        else if (a == "--render-still" && i + 1 < argc) renderStillPath = argv[++i];
        else if (a == "--render-video" && i + 1 < argc) renderVideoPath = argv[++i];
        else if (a == "--spp" && i + 1 < argc) targetSpp = std::clamp(std::atoi(argv[++i]), 1, 256);
        else if (a == "--frames" && i + 1 < argc) videoFrames = std::clamp(std::atoi(argv[++i]), 10, 3600);
        else if (a == "--width" && i + 1 < argc) winW = std::clamp(std::atoi(argv[++i]), 160, 1920);
        else if (a == "--height" && i + 1 < argc) winH = std::clamp(std::atoi(argv[++i]), 90, 1080);
        else if (a == "--angle" && i + 1 < argc) camAngle = std::atof(argv[++i]);
        else if (a == "--radius" && i + 1 < argc) camRadius = std::atof(argv[++i]);
    }
    if (runTests) return runUnitTests();
    if (probeExp2) {
        int empty = 0, solid = 0, tot = 0;
        double bestDE = -1e9;
        mb::Vec3 bestP{};
        for (int ix = -6; ix <= 6; ++ix) {
            for (int iy = -6; iy <= 6; ++iy) {
                for (int iz = -6; iz <= 6; ++iz) {
                    mb::Vec3 p{ix * 0.7, iy * 0.7, iz * 0.7};
                    double d = mb::evalExp2HybridCPU(p);
                    if (d > 0.05) ++empty; else ++solid;
                    ++tot;
                    if (d > bestDE && mb::length(p) < 4.5) { bestDE = d; bestP = p; }
                }
            }
        }
        CameraRig c = makeExp2Camera(0.18);
        mb::FractalFlightPilot fp;
        double minFlightDE = 1e9, maxFlightDE = 0.0;
        int missFrames = 0;
        for (int s = 0; s < 300; ++s) {
            double st = s / 24.0;
            auto prm3 = mb::computeExp3Params(st);
            fp.step(1.0 / 24.0, st, prm3);
            minFlightDE = std::min(minFlightDE, fp.lastDE);
            maxFlightDE = std::max(maxFlightDE, fp.lastDE);
            if (fp.lastLookHitT < 0.0) ++missFrames;
        }
        std::cout << "PROBE_EXP2 empty=" << empty << "/" << tot << " solid=" << solid
                  << " cam0_DE=" << mb::evalExp2HybridCPU(c.pos)
                  << " best_in_core=(" << bestP.x << "," << bestP.y << "," << bestP.z << ") DE=" << bestDE
                  << " | PROBE_EXP3 minDE=" << minFlightDE << " maxDE=" << maxFlightDE
                  << " lookMiss=" << missFrames << "/300\n";
        return 0;
    }

    Display *dpy = XOpenDisplay(nullptr);
    if (!dpy) { std::cerr << "Cannot open X display.\n"; return 1; }
    int attribs[] = {GLX_RGBA, GLX_DEPTH_SIZE, 24, GLX_DOUBLEBUFFER, None};
    XVisualInfo *vi = glXChooseVisual(dpy, DefaultScreen(dpy), attribs);
    if (!vi) { std::cerr << "No GLX visual.\n"; XCloseDisplay(dpy); return 1; }

    Window root = DefaultRootWindow(dpy);
    Colormap cmap = XCreateColormap(dpy, root, vi->visual, AllocNone);
    XSetWindowAttributes swa{};
    swa.colormap = cmap;
    swa.event_mask = ExposureMask | KeyPressMask | StructureNotifyMask;

    Window win = XCreateWindow(dpy, root, 60, 40, winW, winH, 0, vi->depth, InputOutput,
                               vi->visual, CWColormap | CWEventMask, &swa);
    XStoreName(dpy, win, titleForExp(expNum, false, false, winW, winH, 30.0).c_str());
    Atom wmDelete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(dpy, win, &wmDelete, 1);
    XMapWindow(dpy, win);
    XFlush(dpy);

    GLXContext glc = glXCreateContext(dpy, vi, nullptr, GL_TRUE);
    glXMakeCurrent(dpy, win, glc);
    XFree(vi);

    glewExperimental = GL_TRUE;
    if (glewInit() != GLEW_OK) { std::cerr << "GLEW init failed.\n"; return 1; }

    // Allow uncapped 30+ FPS frame pacing instead of dropping from 32 FPS to 20 FPS on 60Hz VSync quantization
    {
        using PFNGLXSWAPINTERVALEXT = void (*)(Display *, GLXDrawable, int);
        using PFNGLXSWAPINTERVALMESA = int (*)(unsigned int);
        auto swapExt = reinterpret_cast<PFNGLXSWAPINTERVALEXT>(
            glXGetProcAddressARB(reinterpret_cast<const GLubyte *>("glXSwapIntervalEXT")));
        if (swapExt) {
            swapExt(dpy, win, 0);
        } else {
            auto swapMesa = reinterpret_cast<PFNGLXSWAPINTERVALMESA>(
                glXGetProcAddressARB(reinterpret_cast<const GLubyte *>("glXSwapIntervalMESA")));
            if (swapMesa) swapMesa(0);
        }
    }

    GLuint progTrace = buildProgram(mb::kQuadVert, shaderForExp(expNum));
    GLuint progResolve = buildProgram(mb::kQuadVert, mb::kResolveFrag);
    if (!progTrace || !progResolve) return 1;

    static constexpr float kQuad[] = {
        -1.0f,-1.0f,0.0f,0.0f,  1.0f,-1.0f,1.0f,0.0f,  1.0f,1.0f,1.0f,1.0f,
        -1.0f,-1.0f,0.0f,0.0f,  1.0f,1.0f,1.0f,1.0f,  -1.0f,1.0f,0.0f,1.0f,
    };
    GLuint vao = 0, vbo = 0;
    glGenVertexArrays(1, &vao);
    glGenBuffers(1, &vbo);
    glBindVertexArray(vao);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(kQuad), kQuad, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0); glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), nullptr);
    glEnableVertexAttribArray(1); glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), reinterpret_cast<void *>(2 * sizeof(float)));

    GLuint fboAcc = 0, texAcc = 0, fboOut = 0, texOut = 0;
    int fboW = 0, fboH = 0;
    auto allocFBOs = [&](int w, int h) {
        if (w == fboW && h == fboH && fboAcc) return;
        fboW = w; fboH = h;
        if (fboAcc) glDeleteFramebuffers(1, &fboAcc);
        if (texAcc) glDeleteTextures(1, &texAcc);
        if (fboOut) glDeleteFramebuffers(1, &fboOut);
        if (texOut) glDeleteTextures(1, &texOut);

        glGenTextures(1, &texAcc);
        glBindTexture(GL_TEXTURE_2D, texAcc);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, w, h, 0, GL_RGBA, GL_FLOAT, nullptr);
        glGenFramebuffers(1, &fboAcc);
        glBindFramebuffer(GL_FRAMEBUFFER, fboAcc);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texAcc, 0);

        glGenTextures(1, &texOut);
        glBindTexture(GL_TEXTURE_2D, texOut);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB8, w, h, 0, GL_RGB, GL_UNSIGNED_BYTE, nullptr);
        glGenFramebuffers(1, &fboOut);
        glBindFramebuffer(GL_FRAMEBUFFER, fboOut);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texOut, 0);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    };
    allocFBOs(winW, winH);

    auto renderAccumulatedFrame = [&](const CameraRig &cam, int spp, float tVal, const mb::Exp3Params *prm3,
                                      const mb::AudioBands &bands, std::vector<uint8_t> *readbackRGB, int fastLiveFlag = 0) {
        allocFBOs(winW, winH);
        glBindVertexArray(vao);
        glDisable(GL_DEPTH_TEST);

        glBindFramebuffer(GL_FRAMEBUFFER, fboAcc);
        glViewport(0, 0, winW, winH);
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        glClear(GL_COLOR_BUFFER_BIT);

        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE);
        glUseProgram(progTrace);
        applyTraceUniforms(progTrace, expNum, winW, winH, cam, tVal, fastLiveFlag, prm3, bands);

        const GLint locSmp = glGetUniformLocation(progTrace, "uSampleIdx");
        for (int s = 0; s < spp; ++s) {
            glUniform1f(locSmp, static_cast<float>(s));
            glDrawArrays(GL_TRIANGLES, 0, 6);
            if ((s & 3) == 3) glFlush();
        }
        glDisable(GL_BLEND);

        glUseProgram(progResolve);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, texAcc);
        glUniform1i(glGetUniformLocation(progResolve, "uAccumTex"), 0);

        if (readbackRGB) {
            glBindFramebuffer(GL_FRAMEBUFFER, fboOut);
            glViewport(0, 0, winW, winH);
            glDrawArrays(GL_TRIANGLES, 0, 6);
            glPixelStorei(GL_PACK_ALIGNMENT, 1);
            glReadPixels(0, 0, winW, winH, GL_RGB, GL_UNSIGNED_BYTE, readbackRGB->data());
        }

        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glViewport(0, 0, winW, winH);
        glDrawArrays(GL_TRIANGLES, 0, 6);
        glXSwapBuffers(dpy, win);
    };

    // Offline HQ Still Mode
    if (!renderStillPath.empty()) {
        const auto t0 = std::chrono::steady_clock::now();
        std::vector<uint8_t> rgb(static_cast<size_t>(winW) * winH * 3);
        mb::AudioBands bands{};
        if (expNum >= 3) {
            mb::AztecSynth synth;
            mb::FractalFlightPilot fp;
            mb::Exp3Params prm3;
            std::vector<float> tmpAudio(2000 * 2);
            const int warmupSteps = (expNum == 4) ? 110 : 65;
            for (int s = 0; s < warmupSteps; ++s) {
                prm3 = mb::computeExp3Params(s / 24.0);
                fp.step(1.0 / 24.0, s / 24.0, prm3);
                if (expNum == 4) {
                    synth.renderBlock(tmpAudio.data(), 2000, false);
                    for (int k = 0; k < 2000; ++k) synth.pushAnalysisFrame(tmpAudio[k * 2], tmpAudio[k * 2 + 1]);
                    synth.updateFFT();
                }
            }
            if (expNum == 4) bands = synth.getBands();
            CameraRig cam;
            cam.pos = fp.pos; cam.fwd = fp.fwd;
            cam.right = mb::normalize(mb::cross(fp.fwd, fp.up));
            cam.up = mb::cross(cam.right, fp.fwd);
            cam.focusDist = static_cast<float>(std::clamp(fp.lastDE * 1.4, 0.8, 3.2));
            cam.localScale = fp.localScale;
            renderAccumulatedFrame(cam, targetSpp, static_cast<float>(warmupSteps / 24.0), &prm3, bands, &rgb);
        } else {
            CameraRig cam = (expNum == 2) ? makeExp2Camera(0.18) : makeOrbitCamera(camAngle, camRadius, camHeight, {0.0, 0.05, 0.0});
            renderAccumulatedFrame(cam, targetSpp, 0.0f, nullptr, bands, &rgb);
        }
        std::string ppmTmp = renderStillPath + ".ppm";
        writePPM(ppmTmp, winW, winH, rgb);
        std::string cmd = "ffmpeg -y -i '" + ppmTmp + "' '" + renderStillPath + "' >/dev/null 2>&1 && rm -f '" + ppmTmp + "'";
        int rc = std::system(cmd.c_str());
        const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        std::cout << "STILL saved=" << renderStillPath << " exp=" << expNum << " res=" << winW << "x" << winH
                  << " spp=" << targetSpp << " time=" << sec << "s rc=" << rc << "\n";
        return rc == 0 ? 0 : 1;
    }

    // Offline HQ Video Mode (streams RGB24 + synced AztecSynth WAV for Exp 4 -> MP4!)
    if (!renderVideoPath.empty()) {
        const auto t0 = std::chrono::steady_clock::now();
        const std::string wavTmp = renderVideoPath + ".audio.wav";
        std::vector<mb::AudioBands> frameBands(static_cast<size_t>(videoFrames));
        std::string ffCmd;
        if (expNum == 4) {
            mb::AztecSynth vidSynth;
            const int spf = mb::kSampleRate / 24;
            std::vector<float> audioPCM(static_cast<size_t>(videoFrames) * spf * 2);
            for (int f = 0; f < videoFrames; ++f) {
                float *dst = audioPCM.data() + static_cast<size_t>(f) * spf * 2;
                vidSynth.renderBlock(dst, spf, false);
                for (int k = 0; k < spf; ++k) vidSynth.pushAnalysisFrame(dst[k * 2], dst[k * 2 + 1]);
                vidSynth.updateFFT();
                frameBands[f] = vidSynth.getBands();
            }
            if (!writeWavPCM16(wavTmp, audioPCM, mb::kSampleRate)) {
                std::cerr << "Failed to write temp WAV.\n";
                return 1;
            }
            ffCmd = "ffmpeg -y -f rawvideo -pixel_format rgb24 -video_size " + std::to_string(winW) + "x" +
                    std::to_string(winH) + " -framerate 24 -i - -i '" + wavTmp +
                    "' -vf vflip -c:v libx264 -pix_fmt yuv420p -crf 18 -c:a aac -b:a 160k -shortest '" +
                    renderVideoPath + "' >/dev/null 2>&1";
        } else {
            ffCmd = "ffmpeg -y -f rawvideo -pixel_format rgb24 -video_size " + std::to_string(winW) + "x" +
                    std::to_string(winH) + " -framerate 24 -i - -vf vflip -c:v libx264 -pix_fmt yuv420p -crf 18 '" +
                    renderVideoPath + "' >/dev/null 2>&1";
        }

        FILE *ff = popen(ffCmd.c_str(), "w");
        if (!ff) { std::cerr << "Failed to open ffmpeg pipe.\n"; return 1; }
        std::vector<uint8_t> rgb(static_cast<size_t>(winW) * winH * 3);
        mb::FractalFlightPilot fp;
        int flatFrames = 0;
        double minStdDev = 1e9;
        for (int f = 0; f < videoFrames; ++f) {
            double u = static_cast<double>(f) / static_cast<double>(videoFrames);
            if (expNum >= 3) {
                double ft = static_cast<double>(f) / 24.0;
                mb::Exp3Params prm3 = mb::computeExp3Params(ft);
                fp.step(1.0 / 24.0, ft, prm3);
                CameraRig cam;
                cam.pos = fp.pos; cam.fwd = fp.fwd;
                cam.right = mb::normalize(mb::cross(fp.fwd, fp.up));
                cam.up = mb::cross(cam.right, fp.fwd);
                cam.focusDist = static_cast<float>(std::clamp(fp.lastDE * 1.4, 0.8, 3.2));
                cam.localScale = fp.localScale;
                renderAccumulatedFrame(cam, targetSpp, static_cast<float>(ft), &prm3, frameBands[f], &rgb, fastVideo ? 1 : 0);
                // Measure real GPU pixel luma std-dev to detect flat empty-sky frames quantitatively
                double s1 = 0.0, s2 = 0.0;
                const size_t npx = static_cast<size_t>(winW) * winH;
                for (size_t px = 0; px < npx; px += 4) {
                    double luma = 0.299 * rgb[px * 3] + 0.587 * rgb[px * 3 + 1] + 0.114 * rgb[px * 3 + 2];
                    s1 += luma;
                    s2 += luma * luma;
                }
                const double nSub = static_cast<double>((npx + 3) / 4);
                const double mean = s1 / nSub;
                const double stddev = std::sqrt(std::max(0.0, s2 / nSub - mean * mean));
                minStdDev = std::min(minStdDev, stddev);
                if (stddev < 22.0) ++flatFrames;
                if (fastVideo && (f % 72 == 0)) {
                    std::cout << "VID_T t=" << ft << " scale=" << fp.localScale << " relDE=" << fp.lastDE
                              << " hitT=" << fp.lastLookHitT << " turn=" << fp.lastTurnRate
                              << " std=" << stddev << " pos=(" << fp.pos.x << "," << fp.pos.y << "," << fp.pos.z << ")\n";
                }
            } else {
                CameraRig cam = (expNum == 2)
                    ? makeExp2Camera(u)
                    : makeOrbitCamera(camAngle + u * 6.283185307,
                                      2.45 - 0.55 * std::sin(u * 6.283185307),
                                      0.55 * std::cos(u * 6.283185307), {0.0, 0.05, 0.0});
                renderAccumulatedFrame(cam, targetSpp, static_cast<float>(u), nullptr, frameBands[f], &rgb, fastVideo ? 1 : 0);
            }
            std::fwrite(rgb.data(), 1, rgb.size(), ff);
        }
        int rc = pclose(ff);
        if (expNum == 4) std::remove(wavTmp.c_str());
        const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        std::cout << "VIDEO saved=" << renderVideoPath << " exp=" << expNum << " frames=" << videoFrames
                  << " spp=" << targetSpp << " res=" << winW << "x" << winH
                  << " flatFrames=" << flatFrames << " minStdDev=" << minStdDev
                  << " time=" << sec << "s rc=" << rc << "\n";
        return rc == 0 ? 0 : 1;
    }

    // Live PulseAudio Synth Thread (skipped in quick GPU --bench mode)
    std::atomic<bool> audioQuit{false};
    std::atomic<bool> audioMuted{false};
    std::atomic<int> activeExpAtomic{expNum};
    std::mutex audioMtx;
    mb::AztecSynth liveSynth;
    mb::AudioBands sharedBands{};
    std::thread audioThread;

    if (benchFrames == 0) {
        audioThread = std::thread([&]() {
            pa_sample_spec ss{};
            ss.format = PA_SAMPLE_FLOAT32LE;
            ss.rate = mb::kSampleRate;
            ss.channels = 2;
            pa_buffer_attr attr{};
            attr.maxlength = static_cast<uint32_t>(-1);
            attr.tlength = 2048 * sizeof(float) * 2;
            attr.prebuf = static_cast<uint32_t>(-1);
            attr.minreq = 512 * sizeof(float) * 2;

            int paErr = 0;
            pa_simple *pa = pa_simple_new(nullptr, "MandelbulberCPP", PA_STREAM_PLAYBACK, nullptr,
                                          "QorikanchaSynth", &ss, nullptr, &attr, &paErr);
            if (!pa) std::cerr << "[audio] PulseAudio open failed (" << pa_strerror(paErr) << "), running visual-only clock.\n";

            constexpr int kBlockFrames = 512;
            std::vector<float> blk(kBlockFrames * 2);
            while (!audioQuit.load(std::memory_order_relaxed)) {
                bool muteNow = audioMuted.load(std::memory_order_relaxed) ||
                               (activeExpAtomic.load(std::memory_order_relaxed) != 4);
                liveSynth.renderBlock(blk.data(), kBlockFrames, muteNow);
                for (int k = 0; k < kBlockFrames; ++k) {
                    liveSynth.pushAnalysisFrame(blk[k * 2], blk[k * 2 + 1]);
                }
                liveSynth.updateFFT();
                {
                    std::lock_guard<std::mutex> lk(audioMtx);
                    sharedBands = liveSynth.getBands();
                }
                if (pa) {
                    int wErr = 0;
                    if (pa_simple_write(pa, blk.data(), blk.size() * sizeof(float), &wErr) < 0) {
                        std::cerr << "[audio] pa_simple_write failed: " << pa_strerror(wErr) << "\n";
                        pa_simple_free(pa);
                        pa = nullptr;
                    }
                } else {
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
            }
            if (pa) {
                int dErr = 0;
                pa_simple_drain(pa, &dErr);
                pa_simple_free(pa);
            }
        });
    }

    // Interactive Progressive Viewer (Auto >= 30 FPS Dynamic Scale Live Flight + Studio HQ when Paused)
    bool running = true;
    bool autoOrbit = true;
    bool forceFullRes = false;
    bool titleDirty = true;
    int accumSpp = 0;
    int liveFrames = 0;
    float dynScale = 0.34f;
    double emaMs = 28.0;
    double curAngle = camAngle;
    double simFlightTime = 0.0;
    mb::FractalFlightPilot livePilot;
    auto tPrev = std::chrono::steady_clock::now();
    auto tTitleUpdate = tPrev;
    auto tBenchStart = tPrev;

    auto switchExp = [&](int newExp) {
        if (newExp == expNum) return;
        GLuint nextProg = buildProgram(mb::kQuadVert, shaderForExp(newExp));
        if (!nextProg) return;
        glDeleteProgram(progTrace);
        progTrace = nextProg;
        expNum = newExp;
        activeExpAtomic.store(newExp, std::memory_order_relaxed);
        accumSpp = 0;
        simFlightTime = 0.0;
        livePilot = mb::FractalFlightPilot{};
        titleDirty = true;
    };

    while (running) {
        const auto tFrameStart = std::chrono::steady_clock::now();
        while (XPending(dpy)) {
            XEvent ev;
            XNextEvent(dpy, &ev);
            if (ev.type == ClientMessage && static_cast<Atom>(ev.xclient.data.l[0]) == wmDelete) running = false;
            else if (ev.type == ConfigureNotify) {
                if (ev.xconfigure.width != winW || ev.xconfigure.height != winH) {
                    winW = std::max(64, ev.xconfigure.width);
                    winH = std::max(64, ev.xconfigure.height);
                    accumSpp = 0;
                    titleDirty = true;
                }
            } else if (ev.type == KeyPress) {
                KeySym ks = XLookupKeysym(&ev.xkey, 0);
                if (ks == XK_Escape) running = false;
                else if (ks == XK_space) { autoOrbit = !autoOrbit; accumSpp = 0; titleDirty = true; }
                else if (ks == XK_m || ks == XK_M) {
                    audioMuted.store(!audioMuted.load(std::memory_order_relaxed), std::memory_order_relaxed);
                    titleDirty = true;
                }
                else if (ks == XK_q || ks == XK_Q) { forceFullRes = !forceFullRes; accumSpp = 0; titleDirty = true; }
                else if (ks == XK_r || ks == XK_R) { simFlightTime = 0.0; livePilot.reset(); accumSpp = 0; }
                else if (ks == XK_1) switchExp(1);
                else if (ks == XK_2) switchExp(2);
                else if (ks == XK_3) switchExp(3);
                else if (ks == XK_4) switchExp(4);
                else if (ks == XK_Left) { curAngle -= 0.08; autoOrbit = false; accumSpp = 0; titleDirty = true; }
                else if (ks == XK_Right) { curAngle += 0.08; autoOrbit = false; accumSpp = 0; titleDirty = true; }
            }
        }

        const bool useFastLive = (expNum == 4 && autoOrbit && !forceFullRes);
        const int renderW = useFastLive ? std::max(256, ((static_cast<int>(winW * dynScale) + 4) & ~7)) : winW;
        const int renderH = useFastLive ? std::max(144, ((static_cast<int>(winH * dynScale) + 4) & ~7)) : winH;
        allocFBOs(renderW, renderH);

        const auto tNow = std::chrono::steady_clock::now();
        const double dt = (benchFrames > 0) ? (1.0 / 30.0) : std::chrono::duration<double>(tNow - tPrev).count();
        tPrev = tNow;

        mb::AudioBands curBands{};
        {
            std::lock_guard<std::mutex> lk(audioMtx);
            curBands = sharedBands;
        }

        mb::Exp3Params prm3 = mb::computeExp3Params(simFlightTime);
        if (autoOrbit) {
            curAngle += dt * 0.28;
            simFlightTime += std::clamp(dt, 0.001, 0.045);
            prm3 = mb::computeExp3Params(simFlightTime);
            if (expNum >= 3) livePilot.step(dt, simFlightTime, prm3);
            accumSpp = 0;
        }
        CameraRig cam;
        if (expNum >= 3) {
            cam.pos = livePilot.pos; cam.fwd = livePilot.fwd;
            cam.right = mb::normalize(mb::cross(livePilot.fwd, livePilot.up));
            cam.up = mb::cross(cam.right, livePilot.fwd);
            cam.focusDist = static_cast<float>(std::clamp(livePilot.lastDE * 1.4, 0.8, 3.2));
            cam.localScale = (expNum == 4) ? livePilot.localScale : 1.0;
        } else if (expNum == 2) {
            cam = makeExp2Camera(std::fmod(curAngle * 0.08, 1.0));
        } else {
            cam = makeOrbitCamera(curAngle, camRadius, camHeight, {0.0, 0.05, 0.0});
        }

        glBindVertexArray(vao);
        glDisable(GL_DEPTH_TEST);
        glBindFramebuffer(GL_FRAMEBUFFER, fboAcc);
        glViewport(0, 0, renderW, renderH);
        if (accumSpp == 0) {
            glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
            glClear(GL_COLOR_BUFFER_BIT);
        }

        const int maxAccSpp = autoOrbit ? 1 : 48;
        if (accumSpp < maxAccSpp) {
            glEnable(GL_BLEND);
            glBlendFunc(GL_ONE, GL_ONE);
            glUseProgram(progTrace);
            applyTraceUniforms(progTrace, expNum, renderW, renderH, cam, static_cast<float>(simFlightTime),
                               useFastLive ? 1 : 0, &prm3, curBands);
            glUniform1f(glGetUniformLocation(progTrace, "uSampleIdx"), static_cast<float>(accumSpp));
            glDrawArrays(GL_TRIANGLES, 0, 6);
            glDisable(GL_BLEND);
            ++accumSpp;
        }

        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glViewport(0, 0, winW, winH);
        glUseProgram(progResolve);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, texAcc);
        glUniform1i(glGetUniformLocation(progResolve, "uAccumTex"), 0);
        glDrawArrays(GL_TRIANGLES, 0, 6);
        glXSwapBuffers(dpy, win);

        const auto tFrameEnd = std::chrono::steady_clock::now();
        const double frameMs = std::chrono::duration<double, std::milli>(tFrameEnd - tFrameStart).count();
        if (liveFrames == 6) emaMs = frameMs;
        else if (liveFrames > 6) emaMs = emaMs * 0.85 + frameMs * 0.15;
        ++liveFrames;

        // Auto-30-FPS Dynamic Resolution Governor (skips initial warmup frames, seeks max res >= 30 FPS)
        if (useFastLive && liveFrames > 14 && (liveFrames % 8 == 0)) {
            if (emaMs > 30.5) dynScale = std::max(0.31f, dynScale * 0.90f);
            else if (emaMs < 26.5) dynScale = std::min(0.75f, dynScale * 1.05f);
        }

        const double titleDt = std::chrono::duration<double>(tFrameEnd - tTitleUpdate).count();
        if (titleDirty || titleDt > 0.65) {
            const double dispFps = (emaMs > 0.5) ? (1000.0 / emaMs) : 30.0;
            XStoreName(dpy, win, titleForExp(expNum, !autoOrbit, audioMuted.load(), renderW, renderH, dispFps).c_str());
            titleDirty = false;
            tTitleUpdate = tFrameEnd;
        }

        if (benchFrames > 0 && liveFrames >= benchFrames) {
            glFinish();
            const double totSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - tBenchStart).count();
            const double avgFps = static_cast<double>(liveFrames) / std::max(totSec, 1e-6);
            std::cout << "BENCH frames=" << liveFrames << " elapsed=" << totSec << "s avg_fps=" << avgFps
                      << " ema_ms=" << emaMs << " res=" << renderW << "x" << renderH
                      << " scale=" << livePilot.localScale << " turn=" << livePilot.lastTurnRate << "\n";
            running = false;
        }
    }

    audioQuit.store(true, std::memory_order_relaxed);
    if (audioThread.joinable()) audioThread.join();

    glDeleteFramebuffers(1, &fboAcc); glDeleteTextures(1, &texAcc);
    glDeleteFramebuffers(1, &fboOut); glDeleteTextures(1, &texOut);
    glDeleteProgram(progTrace); glDeleteProgram(progResolve);
    glDeleteBuffers(1, &vbo); glDeleteVertexArrays(1, &vao);
    glXMakeCurrent(dpy, None, nullptr); glXDestroyContext(dpy, glc);
    XDestroyWindow(dpy, win); XFreeColormap(dpy, cmap); XCloseDisplay(dpy);
    return 0;
}
