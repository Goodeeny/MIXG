#include "dsp/AmpForge.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>

namespace mixg::dsp {
namespace {

using namespace ampparam;

constexpr float kPi = 3.14159265358979f;

// Простой one-pole lowpass/highpass (для tone stack/cab).
inline float lpCoef(float hz, int sr) {
    const float w = 2.f * kPi * std::clamp(hz, 10.f, 0.49f * sr) / static_cast<float>(sr);
    return 1.f - std::exp(-w);   // alpha для y += alpha*(x-y)
}

// Кольцевая линия для chorus и delay.
struct Ring {
    float* buf = nullptr;
    int cap = 0, write = 0;
    bool alloc(int n) {
        buf = new (std::nothrow) float[static_cast<size_t>(n)];
        if (!buf) return false;
        std::memset(buf, 0, sizeof(float) * static_cast<size_t>(n));
        cap = n; write = 0; return true;
    }
    void release() { delete[] buf; buf = nullptr; cap = 0; }
    inline float readF(float d) const noexcept {
        int di = static_cast<int>(d);
        const float fr = d - static_cast<float>(di);
        int r0 = write - di; while (r0 < 0) r0 += cap;
        int r1 = r0 - 1;     if (r1 < 0) r1 += cap;
        return buf[r0] + (buf[r1] - buf[r0]) * fr;
    }
    inline void push(float x) noexcept { buf[write] = x; if (++write >= cap) write = 0; }
};

// Мини-Schroeder для reverb-секции: 4 комба + 2 allpass на канал.
constexpr int kCombs = 4;
struct MiniReverb {
    Ring combL[kCombs], combR[kCombs], apL[2], apR[2];
    float lpL[kCombs] = {0}, lpR[kCombs] = {0};
    float apStateL[2] = {0}, apStateR[2] = {0};
    int combLen[kCombs] = {0};
    int apLen[2] = {0};

    bool alloc(int sr) {
        static const float combMs[kCombs] = {29.7f, 37.1f, 41.1f, 43.7f};
        static const float apMs[2]       = {5.0f, 1.7f};
        const float s = static_cast<float>(sr) / 1000.f;
        for (int i = 0; i < kCombs; ++i) {
            combLen[i] = static_cast<int>(combMs[i] * s);
            if (!combL[i].alloc(combLen[i] + 2)) return false;
            if (!combR[i].alloc(combLen[i] + 2)) return false;
        }
        for (int i = 0; i < 2; ++i) {
            apLen[i] = static_cast<int>(apMs[i] * s) + 1;
            if (!apL[i].alloc(apLen[i] + 2)) return false;
            if (!apR[i].alloc(apLen[i] + 2)) return false;
        }
        return true;
    }
    void release() {
        for (int i = 0; i < kCombs; ++i) { combL[i].release(); combR[i].release(); }
        for (int i = 0; i < 2; ++i) { apL[i].release(); apR[i].release(); }
    }
    void reset() {
        for (int i = 0; i < kCombs; ++i) {
            if (combL[i].buf) std::memset(combL[i].buf, 0, sizeof(float) * combL[i].cap);
            if (combR[i].buf) std::memset(combR[i].buf, 0, sizeof(float) * combR[i].cap);
            combL[i].write = combR[i].write = 0; lpL[i] = lpR[i] = 0.f;
        }
        for (int i = 0; i < 2; ++i) {
            if (apL[i].buf) std::memset(apL[i].buf, 0, sizeof(float) * apL[i].cap);
            if (apR[i].buf) std::memset(apR[i].buf, 0, sizeof(float) * apR[i].cap);
            apL[i].write = apR[i].write = 0; apStateL[i] = apStateR[i] = 0.f;
        }
    }
    // Один сэмпл комба: выход = значение на полной длине назад.
    inline float comb(Ring& r, float* lp, float in, float fb, float damp) noexcept {
        int rd = r.write - (r.cap - 1); if (rd < 0) rd += r.cap;
        const float y = r.buf[rd];
        *lp = y * (1.f - damp) + *lp * damp;
        r.buf[r.write] = in + *lp * fb;
        if (++r.write >= r.cap) r.write = 0;
        return y;
    }
    inline float allpass(Ring& r, float& st, float in, float g) noexcept {
        int rd = r.write - (r.cap - 1); if (rd < 0) rd += r.cap;
        const float d = r.buf[rd];
        const float y = -g * in + d;
        r.buf[r.write] = in + g * y;
        if (++r.write >= r.cap) r.write = 0;
        (void)st;
        return y;
    }
    void process(float& l, float& r, float room, float damp, float mix) noexcept {
        const float fb = std::clamp(0.70f + room * 0.28f, 0.f, 0.98f);
        float cl = 0.f, cr = 0.f;
        for (int i = 0; i < kCombs; ++i) {
            cl += comb(combL[i], &lpL[i], l, fb, damp);
            cr += comb(combR[i], &lpR[i], r, fb, damp);
        }
        cl *= 0.25f; cr *= 0.25f;
        for (int i = 0; i < 2; ++i) {
            cl = allpass(apL[i], apStateL[i], cl, 0.5f);
            cr = allpass(apR[i], apStateR[i], cr, 0.5f);
        }
        l = l * (1.f - mix) + cl * mix;
        r = r * (1.f - mix) + cr * mix;
    }
};

struct State {
    int sampleRate = 48000;

    // Параметры (копии на блок).
    float inputGain = 1.f;
    bool  gateOn = false, compOn = false, distOn = false, ampOn = true;
    bool  chorusOn = false, delayOn = false, reverbOn = false;
    float gateThr = 0.003f, gateRange = 0.01f, gateAtk = 50.f, gateRel = 150.f;
    float compThr = 0.126f, compRatio = 4.f, compAtk = 10.f, compRel = 100.f, compMakeup = 1.f;
    float distDrive = 4.f, distTone = 0.5f, distLevel = 1.f;
    float ampDrive = 1.f, ampBass = 0.f, ampMid = 0.f, ampTreble = 0.f, ampVolume = 1.f, ampPresence = 0.f;
    float chorusRate = 1.f, chorusDepthMs = 5.f, chorusMix = 0.5f;
    float delayTimeMs = 300.f, delayFb = 0.3f, delayMix = 0.3f;
    float reverbSize = 0.5f, reverbDamp = 0.5f, reverbMix = 0.3f;

    // Сглаженные состояния.
    float gateEnv = 0.f;
    float compEnv = 0.f;
    float gateGain = 1.f;
    // tone stack / cabinet one-pole состояния.
    float bassLpL = 0.f, bassLpR = 0.f;
    float trebLpL = 0.f, trebLpR = 0.f;
    float cabLpL = 0.f, cabLpR = 0.f;
    float toneLpL = 0.f, toneLpR = 0.f;   // distortion tone

    // chorus LFO + линия.
    float lfoPhase = 0.f;
    Ring chorusL, chorusR;
    // delay.
    Ring delayL, delayR;
    // reverb.
    MiniReverb reverb;

    // кэш кэшей коэффициентов.
    float meterGr = 0.f;
    int   lastDelaySmp = -1;
};

// tanh-сатурация (distortion / amp drive).
inline float sat(float x) noexcept {
    return std::tanh(x);
}

bool init(void* st, int sr) {
    auto& s = *static_cast<State*>(st);
    s.sampleRate = sr > 0 ? sr : 48000;

    const int chorusCap = static_cast<int>(0.030f * static_cast<float>(s.sampleRate)) + 4;
    if (!s.chorusL.alloc(chorusCap)) return false;
    if (!s.chorusR.alloc(chorusCap)) return false;
    const int delayCap = static_cast<int>(1.5f * static_cast<float>(s.sampleRate)) + 4;
    if (!s.delayL.alloc(delayCap)) return false;
    if (!s.delayR.alloc(delayCap)) return false;
    if (!s.reverb.alloc(s.sampleRate)) return false;
    return true;
}

void destroy(void* st) {
    auto& s = *static_cast<State*>(st);
    s.chorusL.release(); s.chorusR.release();
    s.delayL.release(); s.delayR.release();
    s.reverb.release();
}

void reset(void* st) {
    auto& s = *static_cast<State*>(st);
    s.gateEnv = s.compEnv = 0.f; s.gateGain = 1.f;
    s.bassLpL = s.bassLpR = s.trebLpL = s.trebLpR = 0.f;
    s.cabLpL = s.cabLpR = s.toneLpL = s.toneLpR = 0.f;
    s.lfoPhase = 0.f;
    if (s.chorusL.buf) std::memset(s.chorusL.buf, 0, sizeof(float) * s.chorusL.cap);
    if (s.chorusR.buf) std::memset(s.chorusR.buf, 0, sizeof(float) * s.chorusR.cap);
    s.chorusL.write = s.chorusR.write = 0;
    if (s.delayL.buf) std::memset(s.delayL.buf, 0, sizeof(float) * s.delayL.cap);
    if (s.delayR.buf) std::memset(s.delayR.buf, 0, sizeof(float) * s.delayR.cap);
    s.delayL.write = s.delayR.write = 0;
    s.reverb.reset();
}

inline float dbLin(float db) { return std::pow(10.f, db * 0.05f); }

void set(void* st, const float* v, bool /*bypass*/) {
    auto& s = *static_cast<State*>(st);
    s.inputGain = dbLin(std::clamp(v[kInputGain], -24.f, 24.f));

    s.gateOn   = v[kGateOn] >= 0.5f;
    s.gateThr  = dbLin(std::clamp(v[kGateThresh], -80.f, 0.f));
    s.gateRange = dbLin(-std::clamp(v[kGateRange], 0.f, 80.f));
    s.gateAtk  = std::clamp(v[kGateAttack], 0.5f, 50.f);
    s.gateRel  = std::clamp(v[kGateRelease], 10.f, 1000.f);

    s.compOn    = v[kCompOn] >= 0.5f;
    s.compThr   = dbLin(std::clamp(v[kCompThresh], -60.f, 0.f));
    s.compRatio = std::clamp(v[kCompRatio], 1.f, 20.f);
    s.compAtk   = std::clamp(v[kCompAttack], 0.5f, 100.f);
    s.compRel   = std::clamp(v[kCompRelease], 10.f, 1000.f);
    s.compMakeup = dbLin(std::clamp(v[kCompMakeup], 0.f, 24.f));

    s.distOn    = v[kDistOn] >= 0.5f;
    s.distDrive = std::clamp(v[kDistDrive], 1.f, 30.f);
    s.distTone  = std::clamp(v[kDistTone], 0.05f, 1.f);
    s.distLevel = dbLin(std::clamp(v[kDistLevel], -24.f, 12.f));

    s.ampOn     = v[kAmpOn] >= 0.5f;
    s.ampDrive  = dbLin(std::clamp(v[kAmpDrive], 0.f, 36.f));
    s.ampBass   = std::clamp(v[kAmpBass], -12.f, 12.f);
    s.ampMid    = std::clamp(v[kAmpMid], -12.f, 12.f);
    s.ampTreble = std::clamp(v[kAmpTreble], -12.f, 12.f);
    s.ampVolume = dbLin(std::clamp(v[kAmpVolume], -24.f, 12.f));
    s.ampPresence = std::clamp(v[kAmpPresence], 0.f, 12.f);

    s.chorusOn   = v[kChorusOn] >= 0.5f;
    s.chorusRate = std::clamp(v[kChorusRate], 0.05f, 5.f);
    s.chorusDepthMs = std::clamp(v[kChorusDepth], 0.5f, 20.f);
    s.chorusMix  = std::clamp(v[kChorusMix], 0.f, 1.f);

    s.delayOn     = v[kDelayOn] >= 0.5f;
    s.delayTimeMs = std::clamp(v[kDelayTime], 10.f, 1500.f);
    s.delayFb     = std::clamp(v[kDelayFb], 0.f, 0.95f);
    s.delayMix    = std::clamp(v[kDelayMix], 0.f, 1.f);

    s.reverbOn   = v[kReverbOn] >= 0.5f;
    s.reverbSize = std::clamp(v[kReverbSize], 0.f, 1.f);
    s.reverbDamp = std::clamp(v[kReverbDamp], 0.f, 1.f);
    s.reverbMix  = std::clamp(v[kReverbMix], 0.f, 1.f);
}

void process(void* st, float* L, float* R, PFrames frames, const ScParams&) {
    auto& s = *static_cast<State*>(st);
    if (!s.delayL.buf) return;
    const int n = static_cast<int>(frames);
    const int sr = s.sampleRate;

    // Коэффициенты на блок.
    const float gAtk = std::exp(-1.f / (s.gateAtk * 0.001f * static_cast<float>(sr)));
    const float gRel = std::exp(-1.f / (s.gateRel * 0.001f * static_cast<float>(sr)));
    const float cAtk = std::exp(-1.f / (s.compAtk * 0.001f * static_cast<float>(sr)));
    const float cRel = std::exp(-1.f / (s.compRel * 0.001f * static_cast<float>(sr)));
    const float bassA = lpCoef(200.f, sr);
    const float trebA = lpCoef(3000.f, sr);
    const float cabA  = lpCoef(4500.f, sr);
    const float toneA = lpCoef(400.f + s.distTone * 6000.f, sr);
    const float bassGain = dbLin(s.ampBass);
    const float trebGain = dbLin(s.ampTreble + s.ampPresence);
    const float midGain  = dbLin(s.ampMid);
    const float delaySmp = s.delayTimeMs * 0.001f * static_cast<float>(sr);
    const float chorusBase = 0.008f * static_cast<float>(sr);   // 8 мс
    const float chorusDepth = s.chorusDepthMs * 0.001f * static_cast<float>(sr);
    const float lfoInc = 2.f * kPi * s.chorusRate / static_cast<float>(sr);
    float phase = s.lfoPhase;

    float gateEnv = s.gateEnv, compEnv = s.compEnv, gateGain = s.gateGain;
    float bl = s.bassLpL, br = s.bassLpR, tl = s.trebLpL, tr = s.trebLpR;
    float cl = s.cabLpL, cr = s.cabLpR, tcl = s.toneLpL, tcr = s.toneLpR;
    float minG = 1.f;

    for (int i = 0; i < n; ++i) {
        float l = L[i] * s.inputGain;
        float r = R[i] * s.inputGain;

        // --- Gate (детектор по max|cx|) ---
        if (s.gateOn) {
            const float det = std::max(std::fabs(l), std::fabs(r));
            if (det > gateEnv) gateEnv = det + gAtk * (gateEnv - det);
            else               gateEnv = det + gRel * (gateEnv - det);
            const float target = gateEnv >= s.gateThr ? 1.f : s.gateRange;
            gateGain += 0.002f * (target - gateGain);
            l *= gateGain; r *= gateGain;
        }

        // --- Compressor (peak, linked) ---
        if (s.compOn) {
            const float det = std::max(std::fabs(l), std::fabs(r));
            if (det > compEnv) compEnv = det + cAtk * (compEnv - det);
            else               compEnv = det + cRel * (compEnv - det);
            float g = 1.f;
            if (compEnv > s.compThr && s.compThr > 0.f) {
                const float over = compEnv / s.compThr;
                g = std::pow(over, 1.f / s.compRatio - 1.f);
                if (g < minG) minG = g;
            }
            l *= g * s.compMakeup; r *= g * s.compMakeup;
        }

        // --- Distortion ---
        if (s.distOn) {
            l = sat(l * s.distDrive);
            r = sat(r * s.distDrive);
            // tone (lowpass в зависимости от distTone)
            tcl = l + toneA * (tcl - l); l = tcl;
            tcr = r + toneA * (tcr - r); r = tcr;
            l *= s.distLevel; r *= s.distLevel;
        }

        // --- Amp (drive + 3-band tone stack + presence + volume) ---
        if (s.ampOn) {
            l = sat(l * s.ampDrive); r = sat(r * s.ampDrive);
            bl = l + bassA * (bl - l);   // бас = низкие частоты
            tl = l + trebA * (tl - l);   // ВЧ = высокочастотный LP
            const float midl = l - bl - tl;
            l = bl * bassGain + midl * midGain + tl * trebGain;
            br = r + bassA * (br - r);
            tr = r + trebA * (tr - r);
            const float midr = r - br - tr;
            r = br * bassGain + midr * midGain + tr * trebGain;
            // cabinet: мягкий LP.
            cl = l + cabA * (cl - l); l = cl;
            cr = r + cabA * (cr - r); r = cr;
            l *= s.ampVolume; r *= s.ampVolume;
        }

        // --- Chorus ---
        if (s.chorusOn) {
            phase += lfoInc; if (phase > 2.f * kPi) phase -= 2.f * kPi;
            const float mod = chorusBase + chorusDepth * (0.5f + 0.5f * std::sin(phase));
            const float wl = s.chorusL.readF(mod);
            const float wr = s.chorusR.readF(mod);
            s.chorusL.push(l); s.chorusR.push(r);
            l = l * (1.f - s.chorusMix) + wl * s.chorusMix;
            r = r * (1.f - s.chorusMix) + wr * s.chorusMix;
        }

        // --- Delay ---
        if (s.delayOn) {
            const float dl = s.delayL.readF(delaySmp);
            const float dr = s.delayR.readF(delaySmp);
            s.delayL.push(l + dl * s.delayFb);
            s.delayR.push(r + dr * s.delayFb);
            l = l * (1.f - s.delayMix) + dl * s.delayMix;
            r = r * (1.f - s.delayMix) + dr * s.delayMix;
        }

        L[i] = l; R[i] = r;
    }

    // --- Reverb (блочно, стерео, per-sample внутри) ---
    if (s.reverbOn) {
        for (int i = 0; i < n; ++i) {
            float l = L[i], r = R[i];
            s.reverb.process(l, r, s.reverbSize, s.reverbDamp, s.reverbMix);
            L[i] = l; R[i] = r;
        }
    }

    s.gateEnv = gateEnv; s.compEnv = compEnv; s.gateGain = gateGain;
    s.bassLpL = bl; s.bassLpR = br; s.trebLpL = tl; s.trebLpR = tr;
    s.cabLpL = cl; s.cabLpR = cr; s.toneLpL = tcl; s.toneLpR = tcr;
    s.lfoPhase = phase;
    s.meterGr = minG < 1.f ? -20.f * std::log10(std::max(minG, 1e-6f)) : 0.f;
}

int latency(const void*) { return 0; }

float meter(const void* st, int idx) {
    const auto& s = *static_cast<const State*>(st);
    return idx == kMeterGr ? s.meterGr : 0.f;
}

void processMono(void* st, float* buf, PFrames frames, const ScParams& sc) {
    process(st, buf, buf, frames, sc);
}

// Параметры — порядок и диапазоны совпадают с AmpForge headless schema.json.
const ParamDesc kParams[kNumParams] = {
    { "input_gain",    -24.f,  24.f,   0.f, 0, 0, "dB" },
    { "gate_on",         0.f,   1.f,   0.f, 1, 0, "" },
    { "gate_threshold", -80.f,  0.f, -50.f, 0, 0, "dB" },
    { "gate_range",      0.f,  80.f,  40.f, 0, 0, "dB" },
    { "gate_attack",     0.5f, 50.f,   5.f, 0, 1, "ms" },
    { "gate_release",   10.f, 1000.f, 150.f, 0, 1, "ms" },
    { "comp_on",         0.f,   1.f,   0.f, 1, 0, "" },
    { "comp_threshold", -60.f,  0.f, -18.f, 0, 0, "dB" },
    { "comp_ratio",      1.f,  20.f,   4.f, 0, 1, ":1" },
    { "comp_attack",     0.5f,100.f,  10.f, 0, 1, "ms" },
    { "comp_release",   10.f,1000.f, 100.f, 0, 1, "ms" },
    { "comp_makeup",     0.f,  24.f,   0.f, 0, 0, "dB" },
    { "distortion_on",   0.f,   1.f,   0.f, 1, 0, "" },
    { "distortion_drive",1.f,  30.f,   4.f, 0, 1, "x" },
    { "distortion_tone", 0.05f, 1.f,   0.5f,0, 0, "" },
    { "distortion_level",-24.f, 12.f,   0.f, 0, 0, "dB" },
    { "amp_on",          0.f,   1.f,   1.f, 1, 0, "" },
    { "amp_drive",       0.f,  36.f,   0.f, 0, 0, "dB" },
    { "amp_bass",      -12.f,  12.f,   0.f, 0, 0, "dB" },
    { "amp_mid",       -12.f,  12.f,   0.f, 0, 0, "dB" },
    { "amp_treble",    -12.f,  12.f,   0.f, 0, 0, "dB" },
    { "amp_volume",    -24.f,  12.f,   0.f, 0, 0, "dB" },
    { "amp_presence",    0.f,  12.f,   0.f, 0, 0, "dB" },
    { "chorus_on",       0.f,   1.f,   0.f, 1, 0, "" },
    { "chorus_rate",     0.05f, 5.f,   1.f, 0, 1, "Hz" },
    { "chorus_depth",    0.5f, 20.f,   5.f, 0, 1, "ms" },
    { "chorus_mix",      0.f,   1.f,   0.5f,0, 0, "" },
    { "delay_on",        0.f,   1.f,   0.f, 1, 0, "" },
    { "delay_time",     10.f,1500.f, 300.f, 0, 1, "ms" },
    { "delay_feedback",  0.f,  0.95f,  0.3f,0, 0, "" },
    { "delay_mix",       0.f,   1.f,   0.3f,0, 0, "" },
    { "reverb_on",       0.f,   1.f,   0.f, 1, 0, "" },
    { "reverb_room_size",0.f,   1.f,   0.5f,0, 0, "" },
    { "reverb_damping",  0.f,   1.f,   0.5f,0, 0, "" },
    { "reverb_mix",      0.f,   1.f,   0.3f,0, 0, "" },
};

const MeterDesc kMeters[1] = { { "gain_reduction", "dB" } };

const KernelDesc kDesc = {
    "ampforge",
    kNumParams,
    1,
    static_cast<uint32_t>(sizeof(State)),
    kParams,
    kMeters,
    &init,
    &reset,
    &set,
    &process,
    &processMono,
    &latency,
    &meter,
    &destroy,
};

} // namespace

const KernelDesc& ampForgeDesc() { return kDesc; }

} // namespace mixg::dsp
