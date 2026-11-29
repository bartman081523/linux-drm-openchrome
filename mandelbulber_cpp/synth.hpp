#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <vector>

namespace mb {

constexpr int kSampleRate = 48000;
constexpr double kBPM = 112.0;
constexpr double kTwoPi = 6.28318530717958647692;
constexpr float kPiF = 3.14159265358979323846f;
constexpr int kFftN = 512;
constexpr int kFftBins = kFftN / 2;
constexpr int kDelayLen = 19286;

struct AudioBands {
    float bass = 0.0f;
    float lowMid = 0.0f;
    float highMid = 0.0f;
    float high = 0.0f;
    float rms = 0.0f;
    float kick = 0.0f;
};

class AztecSynth {
public:
    AztecSynth() { initPatterns(); }

    void resetAnalysis() {
        std::lock_guard<std::mutex> lk(mtx_);
        ring_.fill(0.0f);
        writeIdx_ = 0;
        bands_ = {};
        prevBass_ = 0.0f;
    }

    static float midiToHz(float note) {
        return 440.0f * std::pow(2.0f, (note - 69.0f) / 12.0f);
    }

    void renderBlock(float *interleavedStereo, int frames, bool muted) {
        for (int i = 0; i < frames; ++i) {
            auto [l, r] = synthOneSample();
            ring_[writeIdx_] = std::clamp(0.5f * (l + r), -1.5f, 1.5f);
            writeIdx_ = (writeIdx_ + 1u) % kFftN;
            if (muted) {
                interleavedStereo[i * 2 + 0] = 0.0f;
                interleavedStereo[i * 2 + 1] = 0.0f;
            } else {
                interleavedStereo[i * 2 + 0] = l;
                interleavedStereo[i * 2 + 1] = r;
            }
        }
        updateFFT();
    }

    std::pair<float, float> stepSample() { return synthOneSample(); }

    void pushAnalysisFrame(float l, float r) {
        ring_[writeIdx_] = std::clamp(0.5f * (l + r), -1.5f, 1.5f);
        writeIdx_ = (writeIdx_ + 1u) % kFftN;
    }

    void updateFFT() {
        std::array<float, kFftN> re{};
        std::array<float, kFftN> im{};

        for (int i = 0; i < kFftN; ++i) {
            float s = ring_[(writeIdx_ + static_cast<uint32_t>(i)) % kFftN];
            float hann = 0.5f * (1.0f - std::cos(2.0f * kPiF * static_cast<float>(i) / static_cast<float>(kFftN - 1)));
            re[i] = s * hann;
        }
        fftRadix2(re.data(), im.data(), kFftN);

        std::array<float, kFftBins> spec{};
        float sumSq = 0.0f;
        for (int k = 0; k < kFftBins; ++k) {
            float mag = std::sqrt(re[k] * re[k] + im[k] * im[k]) / (0.25f * static_cast<float>(kFftN));
            spec[k] = std::clamp(std::sqrt(mag * 1.45f), 0.0f, 1.0f);
            sumSq += mag * mag;
        }

        auto bandEnergy = [&](int lo, int hi) {
            float s2 = 0.0f, pk = 0.0f;
            int cnt = 0;
            for (int k = lo; k <= hi && k < kFftBins; ++k) {
                float v = spec[k];
                s2 += v * v;
                if (v > pk) pk = v;
                ++cnt;
            }
            float bRms = cnt > 0 ? std::sqrt(s2 / static_cast<float>(cnt)) : 0.0f;
            return std::clamp(0.55f * pk + 0.45f * bRms, 0.0f, 1.0f);
        };

        float bass = bandEnergy(1, 6);
        float lowMid = bandEnergy(7, 22);
        float highMid = bandEnergy(23, 68);
        float high = bandEnergy(69, 190);
        float rms = std::clamp(std::sqrt(sumSq / static_cast<float>(kFftBins)) * 3.0f, 0.0f, 1.0f);

        auto smooth = [](float cur, float target) {
            return (target > cur) ? (cur + 0.72f * (target - cur)) : (cur * 0.85f + target * 0.15f);
        };

        std::lock_guard<std::mutex> lk(mtx_);
        bands_.bass = smooth(bands_.bass, bass);
        bands_.lowMid = smooth(bands_.lowMid, lowMid);
        bands_.highMid = smooth(bands_.highMid, highMid);
        bands_.high = smooth(bands_.high, high);
        bands_.rms = smooth(bands_.rms, rms);
        float kickDelta = std::max(0.0f, (bass - prevBass_) * 3.4f);
        prevBass_ = bass;
        bands_.kick = std::clamp(std::max(bands_.kick * 0.82f, kickDelta), 0.0f, 1.0f);
    }

    AudioBands getBands() {
        std::lock_guard<std::mutex> lk(mtx_);
        return bands_;
    }

private:
    static void fftRadix2(float *re, float *im, int n) {
        for (int i = 1, j = 0; i < n; ++i) {
            int bit = n >> 1;
            for (; j & bit; bit >>= 1) j ^= bit;
            j ^= bit;
            if (i < j) { std::swap(re[i], re[j]); std::swap(im[i], im[j]); }
        }
        for (int len = 2; len <= n; len <<= 1) {
            const float ang = -2.0f * kPiF / static_cast<float>(len);
            const float wlenRe = std::cos(ang), wlenIm = std::sin(ang);
            for (int i = 0; i < n; i += len) {
                float wRe = 1.0f, wIm = 0.0f;
                const int half = len >> 1;
                for (int j = 0; j < half; ++j) {
                    const float uRe = re[i + j], uIm = im[i + j];
                    const float vRe = re[i + j + half] * wRe - im[i + j + half] * wIm;
                    const float vIm = re[i + j + half] * wIm + im[i + j + half] * wRe;
                    re[i + j] = uRe + vRe; im[i + j] = uIm + vIm;
                    re[i + j + half] = uRe - vRe; im[i + j + half] = uIm - vIm;
                    const float nextRe = wRe * wlenRe - wIm * wlenIm;
                    wIm = wRe * wlenIm + wIm * wlenRe; wRe = nextRe;
                }
            }
        }
    }

    void initPatterns() {
        chordRoots_ = {52, 53, 50, 55};
        chordIntervals_ = {{{{0, 7, 12, 15}}, {{0, 7, 12, 16}}, {{0, 7, 12, 15}}, {{0, 5, 10, 14}}}};
        huehuetlPat_ = {100, 0, 0, 55, 0, 0, 85, 0, 100, 0, 65, 0, 0, 80, 0, 45};
        teponPat_ = {0, 0, 1, 0, 2, 0, 0, 1, 0, 2, 0, 1, 2, 0, 2, 1};
        fluteSteps_ = {0, -1, 1, 3, -1, 5, 7, -1, 8, -1, 7, 5, 3, -1, 1, 0};
        scaleOffsets_ = {0, 1, 3, 5, 7, 8, 10, 12, 13};
    }

    float fastNoise() {
        rngState_ ^= rngState_ << 13; rngState_ ^= rngState_ >> 17; rngState_ ^= rngState_ << 5;
        return static_cast<float>(rngState_ & 0xFFFFu) / 32768.0f - 1.0f;
    }

    void triggerStep(int globalStep) {
        const int pStep = globalStep & 15;
        const int barIdx = (globalStep >> 4) & 3;
        const int rootMidi = chordRoots_[barIdx];

        if (huehuetlPat_[pStep] > 0) { kickEnv_ = static_cast<float>(huehuetlPat_[pStep]) / 100.0f; kickPhase_ = 0.0; }
        if (teponPat_[pStep] > 0) { teponFreq_ = (teponPat_[pStep] == 1) ? 245.0f : 328.0f; teponEnv_ = 0.85f; teponPhase_ = 0.0; }
        rattleEnv_ = (pStep & 1) ? 0.42f : 0.78f;

        if ((pStep & 3) == 0) {
            droneTargetHz_ = midiToHz(static_cast<float>(rootMidi - 24));
            if (droneHz_ <= 1.0f) droneHz_ = droneTargetHz_;
            bassPulseEnv_ = 1.0f;
        }
        const int fIdx = fluteSteps_[pStep];
        if (fIdx >= 0) {
            const int semi = scaleOffsets_[fIdx % static_cast<int>(scaleOffsets_.size())];
            const int oct = ((globalStep >> 6) & 1) ? 24 : 12;
            fluteTargetHz_ = midiToHz(static_cast<float>(rootMidi + oct + semi));
            if (fluteHz_ <= 1.0f) fluteHz_ = fluteTargetHz_;
            fluteEnv_ = 1.0f;
        }
        if (pStep == 0 || pStep == 10) {
            const int iv = chordIntervals_[barIdx][(pStep == 0) ? 1 : 3];
            bellHz_ = midiToHz(static_cast<float>(rootMidi + 24 + iv));
            bellEnv_ = (pStep == 0) ? 1.0f : 0.6f;
            bellPhaseC_ = 0.0; bellPhaseM_ = 0.0;
        }
        if (pStep == 0) {
            for (int v = 0; v < 4; ++v) padHz_[v] = midiToHz(static_cast<float>(rootMidi + chordIntervals_[barIdx][v]));
            padEnv_ = 1.0f;
        }
    }

    std::pair<float, float> synthOneSample() {
        const double secPerStep = 60.0 / kBPM / 4.0;
        const double tSec = static_cast<double>(sampleIdx_) / static_cast<double>(kSampleRate);
        const int curStep = static_cast<int>(tSec / secPerStep);
        if (curStep != lastStep_) { lastStep_ = curStep; triggerStep(curStep); }

        const double kFreq = 40.0 + 108.0 * std::pow(static_cast<double>(kickEnv_), 2.8);
        kickPhase_ += kTwoPi * kFreq / kSampleRate; if (kickPhase_ > kTwoPi) kickPhase_ -= kTwoPi;
        const float kOver = static_cast<float>(std::sin(kickPhase_ * 2.02) * 0.22 * kickEnv_ * kickEnv_);
        const float kickSig = (static_cast<float>(std::sin(kickPhase_)) * 0.85f + kOver) * kickEnv_ * 0.72f;
        kickEnv_ *= 0.99935f;

        teponPhase_ += kTwoPi * teponFreq_ / kSampleRate; if (teponPhase_ > kTwoPi) teponPhase_ -= kTwoPi;
        const float teponSig = static_cast<float>(std::sin(teponPhase_) + 0.35 * std::sin(teponPhase_ * 2.71)) * (teponEnv_ * teponEnv_) * 0.26f;
        teponEnv_ *= 0.9989f;

        const float n = fastNoise();
        const float hp = n - prevNoise_; prevNoise_ = n;
        const float rattleSig = hp * (rattleEnv_ * rattleEnv_ * rattleEnv_) * 0.08f;
        rattleEnv_ *= 0.9985f;

        const float sidechain = 1.0f - kickEnv_ * 0.62f;
        droneHz_ += (droneTargetHz_ - droneHz_) * 0.002f;
        dronePhase_ += static_cast<double>(droneHz_) / kSampleRate; if (dronePhase_ >= 1.0) dronePhase_ -= 1.0;
        const float droneSaw = static_cast<float>(dronePhase_ * 2.0 - 1.0);
        const float droneSub = static_cast<float>(std::sin(dronePhase_ * kTwoPi));
        const float cutD = std::clamp(0.05f + 0.14f * bassPulseEnv_ + 0.06f * static_cast<float>(std::sin(tSec * 0.4)), 0.03f, 0.35f);
        droneLp1_ += cutD * ((droneSaw * 0.55f + droneSub * 0.65f) - droneLp1_);
        droneLp2_ += cutD * (droneLp1_ - droneLp2_);
        const float droneSig = droneLp2_ * sidechain * 0.42f;
        bassPulseEnv_ *= 0.99986f;

        fluteHz_ += (fluteTargetHz_ - fluteHz_) * 0.0045f;
        const float vib = 1.0f + 0.012f * static_cast<float>(std::sin(tSec * 29.0));
        flutePhase_ += kTwoPi * (fluteHz_ * vib) / kSampleRate; if (flutePhase_ > kTwoPi) flutePhase_ -= kTwoPi;
        const float breathNoise = (n * 0.14f + fluteLp_ * 0.86f); fluteLp_ = breathNoise;
        const float fluteSig = (static_cast<float>(std::sin(flutePhase_) + 0.18 * std::sin(flutePhase_ * 2.0)) * 0.85f + breathNoise * 0.25f) * fluteEnv_ * 0.20f;
        fluteEnv_ *= 0.99972f;

        bellPhaseM_ += kTwoPi * (bellHz_ * 1.41421356) / kSampleRate; if (bellPhaseM_ > kTwoPi) bellPhaseM_ -= kTwoPi;
        bellPhaseC_ += kTwoPi * bellHz_ / kSampleRate; if (bellPhaseC_ > kTwoPi) bellPhaseC_ -= kTwoPi;
        const float bellSig = static_cast<float>(std::sin(bellPhaseC_ + (3.2 * bellEnv_ * bellEnv_) * std::sin(bellPhaseM_))) * bellEnv_ * 0.16f;
        bellEnv_ *= 0.99978f;

        float padL = 0.0f, padR = 0.0f;
        for (int v = 0; v < 4; ++v) {
            constexpr float det = 0.0052f;
            padPhase_[v][0] += (padHz_[v] * (1.0 - det)) / kSampleRate; if (padPhase_[v][0] >= 1.0) padPhase_[v][0] -= 1.0;
            padPhase_[v][1] += (padHz_[v] * (1.0 + det)) / kSampleRate; if (padPhase_[v][1] >= 1.0) padPhase_[v][1] -= 1.0;
            const float s0 = static_cast<float>(std::sin(padPhase_[v][0] * kTwoPi) + 0.35 * std::sin(padPhase_[v][0] * 2.0 * kTwoPi));
            const float s1 = static_cast<float>(std::sin(padPhase_[v][1] * kTwoPi) + 0.35 * std::sin(padPhase_[v][1] * 2.0 * kTwoPi));
            padL += s0 * 0.65f + s1 * 0.35f; padR += s1 * 0.65f + s0 * 0.35f;
        }
        const float padGain = 0.048f * (0.35f + 0.65f * padEnv_) * sidechain;
        padL *= padGain; padR *= padGain; padEnv_ *= 0.99996f;

        const float dL = delayL_[delayPos_], dR = delayR_[delayPos_];
        delayL_[delayPos_] = (fluteSig * 0.85f + bellSig * 0.70f + teponSig * 0.55f) * 0.42f + dR * 0.52f;
        delayR_[delayPos_] = (fluteSig * 0.65f + bellSig * 0.85f + teponSig * 0.45f) * 0.42f + dL * 0.52f;
        delayPos_ = (delayPos_ + 1) % kDelayLen;

        float mixL = kickSig + teponSig * 0.85f + rattleSig * 0.8f + droneSig + padL + fluteSig + bellSig * 0.7f + dL * 0.62f;
        float mixR = kickSig + teponSig * 1.1f + rattleSig * 1.1f + droneSig + padR + fluteSig * 0.9f + bellSig + dR * 0.62f;
        mixL = mixL / (1.0f + std::abs(mixL) * 0.38f);
        mixR = mixR / (1.0f + std::abs(mixR) * 0.38f);
        ++sampleIdx_;
        return {mixL, mixR};
    }

    std::mutex mtx_;
    std::array<float, kFftN> ring_{};
    uint32_t writeIdx_ = 0;
    AudioBands bands_{};
    float prevBass_ = 0.0f;
    uint64_t sampleIdx_ = 0;
    int lastStep_ = -1;
    uint32_t rngState_ = 0x9E3779B9u;
    float kickEnv_ = 0.0f; double kickPhase_ = 0.0;
    float teponFreq_ = 245.0f, teponEnv_ = 0.0f; double teponPhase_ = 0.0;
    float rattleEnv_ = 0.0f, prevNoise_ = 0.0f;
    float droneHz_ = 41.2f, droneTargetHz_ = 41.2f, bassPulseEnv_ = 0.0f, droneLp1_ = 0.0f, droneLp2_ = 0.0f; double dronePhase_ = 0.0;
    float fluteHz_ = 329.6f, fluteTargetHz_ = 329.6f, fluteEnv_ = 0.0f, fluteLp_ = 0.0f; double flutePhase_ = 0.0;
    float bellHz_ = 659.25f, bellEnv_ = 0.0f; double bellPhaseC_ = 0.0, bellPhaseM_ = 0.0;
    float padHz_[4] = {164.8f, 246.9f, 329.6f, 392.0f}, padEnv_ = 0.0f; double padPhase_[4][2] = {};
    std::vector<float> delayL_ = std::vector<float>(kDelayLen, 0.0f), delayR_ = std::vector<float>(kDelayLen, 0.0f);
    int delayPos_ = 0;
    std::array<int, 4> chordRoots_{}; std::array<std::array<int, 4>, 4> chordIntervals_{};
    std::array<int, 16> huehuetlPat_{}, teponPat_{}, fluteSteps_{}; std::array<int, 9> scaleOffsets_{};
};

} // namespace mb
