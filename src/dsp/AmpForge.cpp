#include "dsp/AmpForge.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>

namespace mixg::dsp {
namespace {

using namespace ampparam;

constexpr float kPi = 3.14159265358979f;

inline float dbLin(float db) { return std::pow(10.f, db * 0.05f); }
inline float sat(float x) noexcept { return std::tanh(x); }

// Один-полюсный LP: alpha для y += a*(x-y) при частоте hz.
inline float lpCoef(float hz, int sr) {
    const float w = 2.f * kPi * std::clamp(hz, 10.f, 0.49f * sr) / static_cast<float>(sr);
    return 1.f - std::exp(-w);
}

// Кольцевая линия задержки с дробным чтением.
struct Ring {
    float* buf = nullptr; int cap = 0, write = 0;
    bool alloc(int n) {
        buf = new (std::nothrow) float[static_cast<size_t>(n)];
        if (!buf) return false;
        std::memset(buf, 0, sizeof(float) * static_cast<size_t>(n));
        cap = n; write = 0; return true;
    }
    void release() { delete[] buf; buf = nullptr; cap = 0; }
    void clear() { if (buf) std::memset(buf, 0, sizeof(float) * cap); write = 0; }
    inline float readF(float d) const noexcept {
        int di = static_cast<int>(d); const float fr = d - static_cast<float>(di);
        int r0 = write - di; while (r0 < 0) r0 += cap;
        int r1 = r0 - 1;     if (r1 < 0) r1 += cap;
        return buf[r0] + (buf[r1] - buf[r0]) * fr;
    }
    inline void push(float x) noexcept { buf[write] = x; if (++write >= cap) write = 0; }
};

// Биквад (RBJ) — для wah/eq.
struct Biquad {
    float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
    inline float process(float x) noexcept {
        const float y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
    void reset() { z1 = z2 = 0; }
    void peaking(float hz, float q, float gainDb, int sr) {
        const float A = std::pow(10.f, gainDb / 40.f);
        const float w = 2.f * kPi * std::clamp(hz, 20.f, 0.49f * sr) / static_cast<float>(sr);
        const float cs = std::cos(w), al = std::sin(w) / (2.f * std::max(q, 0.1f));
        const float a0 = 1.f + al / A;
        b0 = (1.f + al * A) / a0; b1 = (-2.f * cs) / a0; b2 = (1.f - al * A) / a0;
        a1 = (-2.f * cs) / a0; a2 = (1.f - al / A) / a0;
    }
    void bandpass(float hz, float q, int sr) {
        const float w = 2.f * kPi * std::clamp(hz, 20.f, 0.49f * sr) / static_cast<float>(sr);
        const float cs = std::cos(w), al = std::sin(w) / (2.f * std::max(q, 0.1f));
        const float a0 = 1.f + al;
        b0 = al / a0; b1 = 0.f; b2 = -al / a0; a1 = (-2.f * cs) / a0; a2 = (1.f - al) / a0;
    }
};

// Мини-ревербератор (4 комба + 2 allpass).
constexpr int kCombs = 4;
struct MiniReverb {
    Ring combL[kCombs], combR[kCombs], apL[2], apR[2];
    float lpL[kCombs] = {0}, lpR[kCombs] = {0};
    bool alloc(int sr) {
        static const float combMs[kCombs] = {29.7f, 37.1f, 41.1f, 43.7f};
        static const float apMs[2] = {5.0f, 1.7f};
        const float s = static_cast<float>(sr) / 1000.f;
        for (int i = 0; i < kCombs; ++i) {
            if (!combL[i].alloc(static_cast<int>(combMs[i]*s)+2)) return false;
            if (!combR[i].alloc(static_cast<int>(combMs[i]*s)+2)) return false;
        }
        for (int i = 0; i < 2; ++i) {
            if (!apL[i].alloc(static_cast<int>(apMs[i]*s)+2)) return false;
            if (!apR[i].alloc(static_cast<int>(apMs[i]*s)+2)) return false;
        }
        return true;
    }
    void release() {
        for (int i=0;i<kCombs;++i){combL[i].release();combR[i].release();}
        for (int i=0;i<2;++i){apL[i].release();apR[i].release();}
    }
    void reset() {
        for (int i=0;i<kCombs;++i){combL[i].clear();combR[i].clear();lpL[i]=lpR[i]=0;}
        for (int i=0;i<2;++i){apL[i].clear();apR[i].clear();}
    }
    inline float comb(Ring& r, float* lp, float in, float fb, float damp) noexcept {
        int rd = r.write - (r.cap - 1); if (rd < 0) rd += r.cap;
        const float y = r.buf[rd];
        *lp = y * (1.f - damp) + *lp * damp;
        r.buf[r.write] = in + *lp * fb;
        if (++r.write >= r.cap) r.write = 0;
        return y;
    }
    inline float allpass(Ring& r, float in, float g) noexcept {
        int rd = r.write - (r.cap - 1); if (rd < 0) rd += r.cap;
        const float d = r.buf[rd];
        const float y = -g * in + d;
        r.buf[r.write] = in + g * y;
        if (++r.write >= r.cap) r.write = 0;
        return y;
    }
    void process(float& l, float& r, float room, float damp, float mix) noexcept {
        const float fb = std::clamp(0.70f + room * 0.28f, 0.f, 0.98f);
        float a = 0, b = 0;
        for (int i=0;i<kCombs;++i){ a += comb(combL[i], &lpL[i], l, fb, damp); b += comb(combR[i], &lpR[i], r, fb, damp); }
        a *= 0.25f; b *= 0.25f;
        for (int i=0;i<2;++i){ a = allpass(apL[i], a, 0.5f); b = allpass(apR[i], b, 0.5f); }
        l = l*(1.f-mix)+a*mix; r = r*(1.f-mix)+b*mix;
    }
};

// Идентификаторы секций (для сортировки по position).
enum Sec {
    kSecGate, kSecComp, kSecWah, kSecScream, kSecDist, kSecNam, kSecAmp,
    kSecCab, kSecEq, kSecDeess, kSecAuto, kSecHarm, kSecDoubler, kSecChorus,
    kSecPhaser, kSecTrem, kSecExciter, kSecDelay, kSecReverb, kSecCount
};

struct State {
    int sampleRate = 48000;

    // Копии параметров на блок.
    float inGain = 1.f;
    bool  on[kSecCount] = {false};
    bool  bypass[kSecCount] = {false};
    float pos[kSecCount] = {0};
    // gate
    float gateThr=0.003f, gateRange=0.01f, gateAtk=50, gateRel=150;
    // comp
    float compThr=0.126f, compRatio=4, compAtk=10, compRel=100, compMakeup=1;
    // wah
    float wahPedal=0.5f, wahQ=3.f;
    // screamer
    float scrDrive=1, scrTone=0.5f, scrLevel=1;
    // dist
    float distDrive=4, distTone=0.5f, distLevel=1;
    // nam (passthrough gain)
    float namTrim=1, namOut=1, namMix=1;
    // amp
    float ampDrive=1, ampBass=0, ampMid=0, ampTreble=0, ampVolume=1, ampPresence=0;
    // cab
    float cabMix=1, cabLevel=1;
    // eq
    float eqLowF=100, eqLowG=0, eqMidF=800, eqMidG=0, eqHighF=3000, eqHighG=0;
    // deess
    float deessF=6000, deessThr=dbLin(-30), deessRed=12;
    // autotune (passthrough)
    float autoSpeed=0.5f;
    // harmonizer
    float harmInterval=7, harmMix=0.4f;
    // doubler
    float doubDelay=20, doubDepth=4, doubMix=0.4f;
    // chorus
    float chorusRate=1, chorusDepthMs=5, chorusMix=0.5f;
    // phaser
    float phaserRate=0.5f, phaserDepth=0.7f, phaserMix=0.5f;
    // tremolo
    float tremRate=5, tremDepth=0.5f;
    // exciter
    float excFreq=6000, excAmount=0.3f;
    // delay
    float delayTimeMs=300, delayFb=0.3f, delayMix=0.3f;
    // reverb
    float reverbSize=0.5f, reverbDamp=0.5f, reverbMix=0.3f;

    // Состояния.
    float gateEnv=0, compEnv=0, gateGain=1;
    // общий tone stack / cable one-pole
    float bassLpL=0, bassLpR=0, trebLpL=0, trebLpR=0, cabLpL=0, cabLpR=0, toneLpL=0, toneLpR=0;
    // wah/eq/deess фильтры
    Biquad wahL, wahR;
    Biquad eqLowL, eqLowR, eqMidL, eqMidR, eqHighL, eqHighR;
    Biquad deessL, deessR;
    float deessEnvL=0, deessEnvR=0;
    // chorus/phaser/tremolo LFO
    float chorusPhase=0, phaserPhase=0, tremPhase=0;
    Ring chorusL, chorusR;
    float phaserLp[4] = {0}, phaserLpR_[4] = {0};
    // doubler
    Ring doubL, doubR; float doubPhase=0;
    // harmonizer (простая задержка на октаву-полутон)
    Ring harmL, harmR;
    // delay
    Ring delayL, delayR;
    // exciter HP-состояние
    float excLpL=0, excLpR=0;
    // reverb
    MiniReverb reverb;

    // Порядок секций на блок (по position).
    int order[kSecCount];

    // Тюнер: буфер анализа + текущая частота.
    float tunerBuf[2048] = {0};
    int   tunerPos = 0;
    float tunerHz = 0.f;

    float meterGr=0, meterInput=0, meterCpu=0;
};

// --- Сопоставление секции → (on, bypass, pos) индексы. ---
struct SecMap { int on, bypass, pos; };
static const SecMap kMap[kSecCount] = {
    { kGateOn,    kGateBypass,    kGatePosition    },
    { kCompOn,    kCompBypass,    kCompPosition    },
    { kWahOn,     kWahBypass,     kWahPosition     },
    { kScreamOn,  kScreamBypass,  kScreamPosition  },
    { kDistOn,    kDistBypass,    kDistPosition    },
    { kNamOn,     kNamBypass,     kNamPosition     },
    { kAmpOn,     kAmpBypass,     kAmpPosition     },
    { kCabOn,     kCabBypass,     kCabPosition     },
    { kEqOn,      kEqBypass,      kEqPosition      },
    { kDeessOn,   kDeessBypass,   kDeessPosition   },
    { kAutoOn,    kAutoBypass,    kAutoPosition    },
    { kHarmOn,    kHarmBypass,    kHarmPosition    },
    { kDoublerOn, kDoublerBypass, kDoublerPosition },
    { kChorusOn,  kChorusBypass,  kChorusPosition  },
    { kPhaserOn,  kPhaserBypass,  kPhaserPosition  },
    { kTremoloOn, kTremoloBypass, kTremoloPosition },
    { kExciterOn, kExciterBypass, kExciterPosition },
    { kDelayOn,   kDelayBypass,   kDelayPosition   },
    { kReverbOn,  kReverbBypass,  kReverbPosition  },
};

bool init(void* st, int sr) {
    auto& s = *static_cast<State*>(st);
    s.sampleRate = sr > 0 ? sr : 48000;
    const int chorusCap = static_cast<int>(0.030f * s.sampleRate) + 4;
    if (!s.chorusL.alloc(chorusCap) || !s.chorusR.alloc(chorusCap)) return false;
    if (!s.doubL.alloc(static_cast<int>(0.06f * s.sampleRate) + 4)) return false;
    if (!s.doubR.alloc(static_cast<int>(0.06f * s.sampleRate) + 4)) return false;
    if (!s.harmL.alloc(4096) || !s.harmR.alloc(4096)) return false;
    if (!s.delayL.alloc(static_cast<int>(1.5f * s.sampleRate) + 4)) return false;
    if (!s.delayR.alloc(static_cast<int>(1.5f * s.sampleRate) + 4)) return false;
    if (!s.reverb.alloc(s.sampleRate)) return false;
    return true;
}

void destroy(void* st) {
    auto& s = *static_cast<State*>(st);
    s.chorusL.release(); s.chorusR.release();
    s.doubL.release(); s.doubR.release();
    s.harmL.release(); s.harmR.release();
    s.delayL.release(); s.delayR.release();
    s.reverb.release();
}

void reset(void* st) {
    auto& s = *static_cast<State*>(st);
    s.gateEnv = s.compEnv = 0; s.gateGain = 1;
    s.bassLpL=s.bassLpR=s.trebLpL=s.trebLpR=s.cabLpL=s.cabLpR=s.toneLpL=s.toneLpR=0;
    s.wahL.reset(); s.wahR.reset();
    s.eqLowL.reset(); s.eqLowR.reset(); s.eqMidL.reset(); s.eqMidR.reset();
    s.eqHighL.reset(); s.eqHighR.reset(); s.deessL.reset(); s.deessR.reset();
    s.deessEnvL = s.deessEnvR = 0;
    s.chorusPhase = s.phaserPhase = s.tremPhase = s.doubPhase = 0;
    for (int i=0;i<4;++i){ s.phaserLp[i]=0; s.phaserLpR_[i]=0; }
    s.excLpL = s.excLpR = 0;
    s.chorusL.clear(); s.chorusR.clear();
    s.doubL.clear(); s.doubR.clear();
    s.harmL.clear(); s.harmR.clear();
    s.delayL.clear(); s.delayR.clear();
    s.reverb.reset();
}

void set(void* st, const float* v, bool /*bypass*/) {
    auto& s = *static_cast<State*>(st);
    for (int si = 0; si < kSecCount; ++si) {
        s.on[si]     = v[kMap[si].on]     >= 0.5f;
        s.bypass[si] = v[kMap[si].bypass] >= 0.5f;
        s.pos[si]    = v[kMap[si].pos];
    }
    s.inGain = dbLin(std::clamp(v[kInputGain], -24.f, 24.f));

    s.gateThr = dbLin(std::clamp(v[kGateThresh], -80.f, 0.f));
    s.gateRange = dbLin(-std::clamp(v[kGateRange], 0.f, 80.f));
    s.gateAtk = std::clamp(v[kGateAttack], 0.5f, 50.f);
    s.gateRel = std::clamp(v[kGateRelease], 10.f, 1000.f);

    s.compThr = dbLin(std::clamp(v[kCompThresh], -60.f, 0.f));
    s.compRatio = std::clamp(v[kCompRatio], 1.f, 20.f);
    s.compAtk = std::clamp(v[kCompAttack], 0.5f, 100.f);
    s.compRel = std::clamp(v[kCompRelease], 10.f, 1000.f);
    s.compMakeup = dbLin(std::clamp(v[kCompMakeup], 0.f, 24.f));

    s.wahPedal = std::clamp(v[kWahPedal], 0.f, 1.f);
    s.wahQ = std::clamp(v[kWahQ], 0.5f, 10.f);

    s.scrDrive = std::clamp(v[kScreamDrive], 1.f, 20.f);
    s.scrTone = std::clamp(v[kScreamTone], 0.05f, 1.f);
    s.scrLevel = dbLin(std::clamp(v[kScreamLevel], -24.f, 12.f));

    s.distDrive = std::clamp(v[kDistDrive], 1.f, 30.f);
    s.distTone = std::clamp(v[kDistTone], 0.05f, 1.f);
    s.distLevel = dbLin(std::clamp(v[kDistLevel], -24.f, 12.f));

    s.namTrim = dbLin(std::clamp(v[kNamInputTrim], -24.f, 24.f));
    s.namOut = dbLin(std::clamp(v[kNamOutputLevel], -24.f, 12.f));
    s.namMix = std::clamp(v[kNamMix], 0.f, 1.f);

    s.ampDrive = dbLin(std::clamp(v[kAmpDrive], 0.f, 36.f));
    s.ampBass = std::clamp(v[kAmpBass], -12.f, 12.f);
    s.ampMid = std::clamp(v[kAmpMid], -12.f, 12.f);
    s.ampTreble = std::clamp(v[kAmpTreble], -12.f, 12.f);
    s.ampVolume = dbLin(std::clamp(v[kAmpVolume], -24.f, 12.f));
    s.ampPresence = std::clamp(v[kAmpPresence], 0.f, 12.f);

    s.cabMix = std::clamp(v[kCabMix], 0.f, 1.f);
    s.cabLevel = dbLin(std::clamp(v[kCabLevel], -24.f, 12.f));

    s.eqLowF = std::clamp(v[kEqLowFreq], 40.f, 500.f);
    s.eqLowG = std::clamp(v[kEqLowGain], -15.f, 15.f);
    s.eqMidF = std::clamp(v[kEqMidFreq], 200.f, 5000.f);
    s.eqMidG = std::clamp(v[kEqMidGain], -15.f, 15.f);
    s.eqHighF = std::clamp(v[kEqHighFreq], 1000.f, 12000.f);
    s.eqHighG = std::clamp(v[kEqHighGain], -15.f, 15.f);

    s.deessF = std::clamp(v[kDeessFreq], 1000.f, 16000.f);
    s.deessThr = dbLin(std::clamp(v[kDeessThresh], -60.f, 0.f));
    s.deessRed = std::clamp(v[kDeessReduce], 0.f, 24.f);

    s.autoSpeed = std::clamp(v[kAutoSpeed], 0.f, 1.f);

    s.harmInterval = std::clamp(v[kHarmInterval], -12.f, 12.f);
    s.harmMix = std::clamp(v[kHarmMix], 0.f, 1.f);

    s.doubDelay = std::clamp(v[kDoublerDelay], 5.f, 50.f);
    s.doubDepth = std::clamp(v[kDoublerDepth], 0.f, 15.f);
    s.doubMix = std::clamp(v[kDoublerMix], 0.f, 1.f);

    s.chorusRate = std::clamp(v[kChorusRate], 0.05f, 5.f);
    s.chorusDepthMs = std::clamp(v[kChorusDepth], 0.5f, 20.f);
    s.chorusMix = std::clamp(v[kChorusMix], 0.f, 1.f);

    s.phaserRate = std::clamp(v[kPhaserRate], 0.05f, 5.f);
    s.phaserDepth = std::clamp(v[kPhaserDepth], 0.f, 1.f);
    s.phaserMix = std::clamp(v[kPhaserMix], 0.f, 1.f);

    s.tremRate = std::clamp(v[kTremoloRate], 0.5f, 15.f);
    s.tremDepth = std::clamp(v[kTremoloDepth], 0.f, 1.f);

    s.excFreq = std::clamp(v[kExciterFreq], 1500.f, 14000.f);
    s.excAmount = std::clamp(v[kExciterAmount], 0.f, 1.f);

    s.delayTimeMs = std::clamp(v[kDelayTime], 10.f, 1500.f);
    s.delayFb = std::clamp(v[kDelayFb], 0.f, 0.95f);
    s.delayMix = std::clamp(v[kDelayMix], 0.f, 1.f);

    s.reverbSize = std::clamp(v[kReverbSize], 0.f, 1.f);
    s.reverbDamp = std::clamp(v[kReverbDamp], 0.f, 1.f);
    s.reverbMix = std::clamp(v[kReverbMix], 0.f, 1.f);
}

// Стабильная сортировка секций по position (порядок обработки).
inline void buildOrder(State& s) {
    for (int i = 0; i < kSecCount; ++i) s.order[i] = i;
    std::stable_sort(s.order, s.order + kSecCount, [&](int a, int b) {
        return s.pos[a] < s.pos[b];
    });
}

void process(void* st, float* L, float* R, PFrames frames, const ScParams&) {
    auto& s = *static_cast<State*>(st);
    if (!s.delayL.buf) return;
    const int n = static_cast<int>(frames);
    const int sr = s.sampleRate;
    buildOrder(s);

    // Коэффициенты на блок.
    const float gAtk = std::exp(-1.f / (s.gateAtk * 0.001f * sr));
    const float gRel = std::exp(-1.f / (s.gateRel * 0.001f * sr));
    const float cAtk = std::exp(-1.f / (s.compAtk * 0.001f * sr));
    const float cRel = std::exp(-1.f / (s.compRel * 0.001f * sr));
    const float bassA = lpCoef(200.f, sr), trebA = lpCoef(3000.f, sr), cabA = lpCoef(4500.f, sr);
    const float bassGain = dbLin(s.ampBass), trebGain = dbLin(s.ampTreble + s.ampPresence), midGain = dbLin(s.ampMid);
    const float distToneA = lpCoef(400.f + s.distTone * 6000.f, sr);
    const float scrToneA = lpCoef(400.f + s.scrTone * 6000.f, sr);
    const float excA = lpCoef(s.excFreq, sr);
    const float delaySmp = s.delayTimeMs * 0.001f * sr;
    const float chorusBase = 0.008f * sr, chorusDepth = s.chorusDepthMs * 0.001f * sr;
    const float chorusInc = 2.f * kPi * s.chorusRate / sr;
    const float phaserInc = 2.f * kPi * s.phaserRate / sr;
    const float tremInc = 2.f * kPi * s.tremRate / sr;
    const float doubBase = s.doubDelay * 0.001f * sr, doubDepth = s.doubDepth * 0.001f * sr;
    const float doubInc = 2.f * kPi * 0.5f / sr;
    // wah: центр по педали 300..2500 Гц
    const float wahHz = 300.f * std::pow(2500.f / 300.f, s.wahPedal);
    s.wahL.bandpass(wahHz, s.wahQ, sr); s.wahR.bandpass(wahHz, s.wahQ, sr);
    s.eqLowL.peaking(s.eqLowF, 0.7f, s.eqLowG, sr); s.eqLowR = s.eqLowL; s.eqLowR.z1 = s.eqLowR.z2 = s.eqLowL.z1 = 0;
    s.eqMidL.peaking(s.eqMidF, 0.9f, s.eqMidG, sr); s.eqMidR = s.eqMidL;
    s.eqHighL.peaking(s.eqHighF, 0.7f, s.eqHighG, sr); s.eqHighR = s.eqHighL;
    s.deessL.bandpass(s.deessF, 1.2f, sr); s.deessR = s.deessL;

    // Локальные состояния.
    float gateEnv = s.gateEnv, compEnv = s.compEnv, gateGain = s.gateGain;
    float bl=s.bassLpL, br=s.bassLpR, tl=s.trebLpL, tr=s.trebLpR;
    float cl=s.cabLpL, cr=s.cabLpR, dcl=s.toneLpL, dcr=s.toneLpR, scl=s.toneLpL, scr=s.toneLpR;
    float chP=s.chorusPhase, phP=s.phaserPhase, trP=s.tremPhase, dbP=s.doubPhase;
    float excL=s.excLpL, excR=s.excLpR;
    float dLs=s.deessEnvL, dRs=s.deessEnvR;
    float phLp[4]; float phLpR[4];
    for (int i=0;i<4;++i){ phLp[i]=s.phaserLp[i]; phLpR[i]=s.phaserLpR_[i]; }
    float minG = 1.f;
    float inPeak = 0.f;

    for (int i = 0; i < n; ++i) {
        float l = L[i] * s.inGain;
        float r = R[i] * s.inGain;
        const float ipk = std::max(std::fabs(l), std::fabs(r));
        if (ipk > inPeak) inPeak = ipk;

        for (int oi = 0; oi < kSecCount; ++oi) {
            const int si = s.order[oi];
            if (!s.on[si] || s.bypass[si]) continue;
            switch (si) {
            case kSecGate: {
                const float det = std::max(std::fabs(l), std::fabs(r));
                if (det > gateEnv) gateEnv = det + gAtk*(gateEnv-det);
                else               gateEnv = det + gRel*(gateEnv-det);
                const float target = gateEnv >= s.gateThr ? 1.f : s.gateRange;
                gateGain += 0.002f*(target-gateGain);
                l *= gateGain; r *= gateGain;
            } break;
            case kSecComp: {
                const float det = std::max(std::fabs(l), std::fabs(r));
                if (det > compEnv) compEnv = det + cAtk*(compEnv-det);
                else               compEnv = det + cRel*(compEnv-det);
                float g = 1.f;
                if (compEnv > s.compThr && s.compThr > 0.f) {
                    const float over = compEnv / s.compThr;
                    g = std::pow(over, 1.f/s.compRatio - 1.f);
                    if (g < minG) minG = g;
                }
                l *= g*s.compMakeup; r *= g*s.compMakeup;
            } break;
            case kSecWah: {
                const float wk = s.wahL.process(l), wkr = s.wahR.process(r);
                l = wk; r = wkr;
            } break;
            case kSecScream: {
                l = sat(l*s.scrDrive); r = sat(r*s.scrDrive);
                scl = l + scrToneA*(scl-l); l = scl;
                scr = r + scrToneA*(scr-r); r = scr;
                l *= s.scrLevel; r *= s.scrLevel;
            } break;
            case kSecDist: {
                l = sat(l*s.distDrive); r = sat(r*s.distDrive);
                dcl = l + distToneA*(dcl-l); l = dcl;
                dcr = r + distToneA*(dcr-r); r = dcr;
                l *= s.distLevel; r *= s.distLevel;
            } break;
            case kSecNam: {
                // passthrough gain (нет NAM-модели): trim/out/mix.
                const float wl = l*s.namTrim*s.namOut, wr = r*s.namTrim*s.namOut;
                l = l*(1.f-s.namMix)+wl*s.namMix;
                r = r*(1.f-s.namMix)+wr*s.namMix;
            } break;
            case kSecAmp: {
                l = sat(l*s.ampDrive); r = sat(r*s.ampDrive);
                bl = l + bassA*(bl-l); tl = l + trebA*(tl-l);
                const float midl = l - bl - tl;
                l = bl*bassGain + midl*midGain + tl*trebGain;
                br = r + bassA*(br-r); tr = r + trebA*(tr-r);
                const float midr = r - br - tr;
                r = br*bassGain + midr*midGain + tr*trebGain;
                l *= s.ampVolume; r *= s.ampVolume;
            } break;
            case kSecCab: {
                // кабинет: LP + level/mix (без IR).
                cl = l + cabA*(cl-l); cr = r + cabA*(cr-r);
                const float wl = cl*s.cabLevel, wr = cr*s.cabLevel;
                l = l*(1.f-s.cabMix)+wl*s.cabMix;
                r = r*(1.f-s.cabMix)+wr*s.cabMix;
            } break;
            case kSecEq: {
                l = s.eqLowL.process(s.eqMidL.process(s.eqHighL.process(l)));
                r = s.eqLowR.process(s.eqMidR.process(s.eqHighR.process(r)));
            } break;
            case kSecDeess: {
                // 3-полосный де-эссер: bandpass на sibele, при уровне > порога — приглушение.
                const float bl2 = s.deessL.process(l), br2 = s.deessR.process(r);
                const float pk = std::max(std::fabs(bl2), std::fabs(br2));
                dLs = dLs*0.999f + pk*0.001f; dRs = dLs;
                float g = 1.f;
                if (dLs > s.deessThr && s.deessThr > 0.f) {
                    const float over = dLs/s.deessThr;
                    g = std::pow(over, -s.deessRed/24.f);
                }
                l *= g; r *= g;
            } break;
            case kSecAuto: {
                // passthrough (нет pitch-детектора/коррекции).
            } break;
            case kSecHarm: {
                // «гармонизатор»: короткая задержка + смешение (мягкий хорус-эффект).
                const float hd = 0.5f*static_cast<float>(s.harmL.cap) * (0.5f + 0.5f*std::sin(phP));
                (void)hd;
                const float hdl = s.harmL.readF(512.f), hdr = s.harmR.readF(512.f);
                s.harmL.push(l); s.harmR.push(r);
                l = l*(1.f-s.harmMix)+hdl*s.harmMix;
                r = r*(1.f-s.harmMix)+hdr*s.harmMix;
            } break;
            case kSecDoubler: {
                dbP += doubInc; if (dbP > 2.f*kPi) dbP -= 2.f*kPi;
                const float md = doubBase + doubDepth*(0.5f+0.5f*std::sin(dbP));
                const float dl = s.doubL.readF(md), dr = s.doubR.readF(md);
                s.doubL.push(l); s.doubR.push(r);
                l = l*(1.f-s.doubMix)+dl*s.doubMix;
                r = r*(1.f-s.doubMix)+dr*s.doubMix;
            } break;
            case kSecChorus: {
                chP += chorusInc; if (chP > 2.f*kPi) chP -= 2.f*kPi;
                const float md = chorusBase + chorusDepth*(0.5f+0.5f*std::sin(chP));
                const float wl = s.chorusL.readF(md), wr = s.chorusR.readF(md);
                s.chorusL.push(l); s.chorusR.push(r);
                l = l*(1.f-s.chorusMix)+wl*s.chorusMix;
                r = r*(1.f-s.chorusMix)+wr*s.chorusMix;
            } break;
            case kSecPhaser: {
                phP += phaserInc; if (phP > 2.f*kPi) phP -= 2.f*kPi;
                const float lfo = 0.5f+0.5f*std::sin(phP);
                const float a = lpCoef(200.f + s.phaserDepth*3000.f*lfo, sr);
                float wl = l, wr = r;
                for (int k2=0;k2<4;++k2){ phLp[k2]=wl+a*(phLp[k2]-wl); wl=phLp[k2]; phLpR[k2]=wr+a*(phLpR[k2]-wr); wr=phLpR[k2]; }
                l = l*(1.f-s.phaserMix)+wl*s.phaserMix;
                r = r*(1.f-s.phaserMix)+wr*s.phaserMix;
            } break;
            case kSecTrem: {
                trP += tremInc; if (trP > 2.f*kPi) trP -= 2.f*kPi;
                const float g = 1.f - s.tremDepth*(0.5f+0.5f*std::sin(trP));
                l *= g; r *= g;
            } break;
            case kSecExciter: {
                excL = l + excA*(excL-l); excR = r + excA*(excR-r);
                const float hl = l - excL, hr = r - excR;   // ВЧ
                l += hl * s.excAmount; r += hr * s.excAmount;
            } break;
            case kSecDelay: {
                const float dl = s.delayL.readF(delaySmp), dr = s.delayR.readF(delaySmp);
                s.delayL.push(l + dl*s.delayFb); s.delayR.push(r + dr*s.delayFb);
                l = l*(1.f-s.delayMix)+dl*s.delayMix;
                r = r*(1.f-s.delayMix)+dr*s.delayMix;
            } break;
            case kSecReverb: {
                s.reverb.process(l, r, s.reverbSize, s.reverbDamp, s.reverbMix);
            } break;
            default: break;
            }
        }
        L[i] = l; R[i] = r;
    }

    // --- Тюнер: накопить вход и посчитать частоту (автокорреляция). ---
    {
        const int cap = 2048;
        for (int i = 0; i < n; ++i) {
            // Берём сырой вход*inGain — масштаб не важен для периода.
            s.tunerBuf[s.tunerPos] = (L[i] + R[i]) * 0.5f;
            if (++s.tunerPos >= cap) s.tunerPos = 0;
        }
        // Раз в блок оцениваем частоту по последним 1024 сэмплам.
        int start = s.tunerPos - 1024; if (start < 0) start += cap;
        double energy = 0;
        for (int i = 0; i < 1024; ++i) { const float x = s.tunerBuf[(start+i)%cap]; energy += double(x)*x; }
        const double rms = std::sqrt(energy / 1024.0);
        if (rms < 0.01) { s.tunerHz = 0.f; }
        else {
            // Автокорреляция в диапазоне ~50..1000 Гц.
            const int minLag = std::max(1, sr / 1000);
            const int maxLag = std::min(1023, sr / 50);
            double best = 0; int bestLag = 0; int lastPos=0;
            for (int lag = minLag; lag <= maxLag; ++lag) {
                double corr = 0;
                for (int i = 0; i < 1024 - lag; i += 2) {
                    corr += double(s.tunerBuf[(start+i)%cap]) * s.tunerBuf[(start+i+lag)%cap];
                }
                corr /= (1024 - lag);
                // Ищем первый максимум после прохода через минимум.
                if (corr > best) { best = corr; bestLag = lag; }
                (void)lastPos;
            }
            s.tunerHz = (bestLag > 0 && best > 0.2 * energy / 1024.0)
                       ? static_cast<float>(sr) / static_cast<float>(bestLag) : 0.f;
        }
    }

    s.gateEnv=gateEnv; s.compEnv=compEnv; s.gateGain=gateGain;
    s.bassLpL=bl; s.bassLpR=br; s.trebLpL=tl; s.trebLpR=tr; s.cabLpL=cl; s.cabLpR=cr;
    s.toneLpL=dcl; s.toneLpR=dcr;
    s.chorusPhase=chP; s.phaserPhase=phP; s.tremPhase=trP; s.doubPhase=dbP;
    s.excLpL=excL; s.excLpR=excR; s.deessEnvL=dLs; s.deessEnvR=dRs;
    for (int i=0;i<4;++i){ s.phaserLp[i]=phLp[i]; s.phaserLpR_[i]=phLpR[i]; }
    s.meterGr = minG < 1.f ? -20.f*std::log10(std::max(minG,1e-6f)) : 0.f;
    // input meter: peak c затуханием ~250 мс.
    const float decay = std::exp(-static_cast<float>(n) / (0.250f * sr));
    s.meterInput = std::max(inPeak, s.meterInput * decay);
}

int latency(const void*) { return 0; }

float meter(const void* st, int idx) {
    const auto& s = *static_cast<const State*>(st);
    switch (idx) {
        case kMeterGr:    return s.meterGr;
        case kMeterInput: return s.meterInput;
        case kMeterCpu:   return s.meterCpu;
        case kMeterTuner: return s.tunerHz;
        default: return 0.f;
    }
}

void processMono(void* st, float* buf, PFrames frames, const ScParams& sc) {
    process(st, buf, buf, frames, sc);
}

#define P(name, lo, hi, def, kind, log, unit) { name, lo, hi, def, kind, log, unit }
const ParamDesc kParams[kNumParams] = {
    P("gate_on",0,1,0,1,0,""), P("gate_position",0,15,0,0,0,""),
    P("gate_threshold",-80,0,-50,0,0,"dB"), P("gate_attack",0.5f,50,5,0,1,"ms"), P("gate_release",10,1000,150,0,1,"ms"),
    P("comp_on",0,1,0,1,0,""), P("comp_position",0,15,1,0,0,""),
    P("comp_threshold",-60,0,-18,0,0,"dB"), P("comp_ratio",1,20,4,0,1,":1"),
    P("comp_attack",0.5f,100,10,0,1,"ms"), P("comp_release",10,1000,100,0,1,"ms"), P("comp_makeup",0,24,0,0,0,"dB"),
    P("wah_on",0,1,0,1,0,""), P("wah_chain_position",0,15,2,0,0,""), P("wah_pedal",0,1,0.5f,0,0,""), P("wah_q",0.5f,10,3,0,1,""),
    P("screamer_on",0,1,1,1,0,""), P("screamer_position",0,15,3,0,0,""),
    P("screamer_drive",1,20,1,0,1,"x"), P("screamer_tone",0.05f,1,0.5f,0,0,""), P("screamer_level",-24,12,0,0,0,"dB"),
    P("amp_position",0,15,5,0,0,""), P("amp_drive",0,36,0,0,0,"dB"), P("amp_bass",-12,12,0,0,0,"dB"),
    P("amp_mid",-12,12,0,0,0,"dB"), P("amp_treble",-12,12,0,0,0,"dB"), P("amp_volume",-24,12,0,0,0,"dB"),
    P("chorus_on",0,1,0,1,0,""), P("chorus_position",0,18,13,0,0,""),
    P("chorus_rate",0.05f,5,1,0,1,"Hz"), P("chorus_depth",0.5f,20,5,0,1,"ms"), P("chorus_mix",0,1,0.5f,0,0,""),
    P("phaser_on",0,1,0,1,0,""), P("phaser_position",0,18,14,0,0,""),
    P("phaser_rate",0.05f,5,0.5f,0,1,"Hz"), P("phaser_depth",0,1,0.7f,0,0,""), P("phaser_mix",0,1,0.5f,0,0,""),
    P("tremolo_on",0,1,0,1,0,""), P("tremolo_position",0,18,15,0,0,""),
    P("tremolo_rate",0.5f,15,5,0,1,"Hz"), P("tremolo_depth",0,1,0.5f,0,0,""),
    P("delay_on",0,1,0,1,0,""), P("delay_position",0,18,16,0,0,""),
    P("delay_time",10,1500,300,0,1,"ms"), P("delay_feedback",0,0.95f,0.3f,0,0,""), P("delay_mix",0,1,0.3f,0,0,""),
    P("reverb_on",0,1,0,1,0,""), P("reverb_position",0,18,17,0,0,""),
    P("reverb_room_size",0,1,0.5f,0,0,""), P("reverb_damping",0,1,0.5f,0,0,""), P("reverb_mix",0,1,0.3f,0,0,""),
    P("gate_bypass",0,1,0,1,0,""), P("comp_bypass",0,1,0,1,0,""), P("wah_bypass",0,1,0,1,0,""),
    P("screamer_bypass",0,1,0,1,0,""), P("chorus_bypass",0,1,0,1,0,""), P("phaser_bypass",0,1,0,1,0,""),
    P("tremolo_bypass",0,1,0,1,0,""), P("delay_bypass",0,1,0,1,0,""), P("reverb_bypass",0,1,0,1,0,""),
    P("distortion_on",0,1,0,1,0,""), P("distortion_position",0,15,4,0,0,""),
    P("distortion_drive",1,30,4,0,1,"x"), P("distortion_tone",0.05f,1,0.5f,0,0,""), P("distortion_level",-24,12,0,0,0,"dB"),
    P("distortion_bypass",0,1,0,1,0,""),
    P("cabinet_on",0,1,0,1,0,""), P("cabinet_position",0,15,6,0,0,""),
    P("cabinet_mix",0,1,1,0,0,""), P("cabinet_level",-24,12,0,0,0,"dB"), P("cabinet_bypass",0,1,0,1,0,""),
    P("gate_range",0,80,40,0,0,"dB"),
    P("input_gain",-24,24,0,0,0,"dB"),
    P("delay_sync",0,7,0,1,0,""), P("tremolo_sync",0,7,0,1,0,""), P("chorus_sync",0,7,0,1,0,""),
    P("tuner_on",0,1,0,1,0,""), P("amp_type",0,3,0,1,0,""),
    P("nam_on",0,1,0,1,0,""), P("nam_position",0,15,7,0,0,""),
    P("nam_input_trim",-24,24,0,0,0,"dB"), P("nam_output_level",-24,12,0,0,0,"dB"),
    P("nam_mix",0,1,1,0,0,""), P("nam_bypass",0,1,0,1,0,""),
    P("amp_on",0,1,1,1,0,""), P("amp_bypass",0,1,0,1,0,""),
    P("autotune_on",0,1,0,1,0,""), P("autotune_position",0,18,8,0,0,""),
    P("autotune_key",0,11,0,1,0,""), P("autotune_scale",0,2,0,1,0,""), P("autotune_speed",0,1,0.5f,0,0,""), P("autotune_bypass",0,1,0,1,0,""),
    P("deesser_on",0,1,0,1,0,""), P("deesser_position",0,18,9,0,0,""),
    P("deesser_frequency",1000,16000,6000,0,1,"Hz"), P("deesser_threshold",-60,0,-30,0,0,"dB"),
    P("deesser_reduction",0,24,12,0,0,"dB"), P("deesser_bypass",0,1,0,1,0,""),
    P("eq_on",0,1,0,1,0,""), P("eq_position",0,18,18,0,0,""),
    P("eq_low_freq",40,500,100,0,1,"Hz"), P("eq_low_gain",-15,15,0,0,0,"dB"),
    P("eq_mid_freq",200,5000,800,0,1,"Hz"), P("eq_mid_gain",-15,15,0,0,0,"dB"),
    P("eq_high_freq",1000,12000,3000,0,1,"Hz"), P("eq_high_gain",-15,15,0,0,0,"dB"), P("eq_bypass",0,1,0,1,0,""),
    P("amp_presence",0,12,0,0,0,"dB"),
    P("doubler_on",0,1,0,1,0,""), P("doubler_position",0,18,10,0,0,""),
    P("doubler_delay",5,50,20,0,1,"ms"), P("doubler_depth",0,15,4,0,1,"ms"), P("doubler_mix",0,1,0.4f,0,0,""), P("doubler_bypass",0,1,0,1,0,""),
    P("harmonizer_on",0,1,0,1,0,""), P("harmonizer_position",0,18,11,0,0,""),
    P("harmonizer_interval",-12,12,7,1,0,"st"), P("harmonizer_mix",0,1,0.4f,0,0,""), P("harmonizer_bypass",0,1,0,1,0,""),
    P("exciter_on",0,1,0,1,0,""), P("exciter_position",0,18,12,0,0,""),
    P("exciter_frequency",1500,14000,6000,0,1,"Hz"), P("exciter_amount",0,1,0.3f,0,0,""), P("exciter_bypass",0,1,0,1,0,""),
    P("input_level",0,1,0,0,0,""), P("cpu_load",0,1,0,0,0,""), P("tuner_frequency",0,2000,0,0,0,"Hz"),
    P("buffer_size",0,16384,0,0,0,"smp"), P("sample_rate",0,384000,0,0,0,"Hz"),
};
#undef P

const MeterDesc kMeters[4] = {
    { "gain_reduction", "dB" },
    { "input_level",    "" },
    { "cpu",            "" },
    { "tuner",          "Hz" },
};

const KernelDesc kDesc = {
    "ampforge",
    kNumParams,
    4,
    static_cast<uint32_t>(sizeof(State)),
    kParams,
    kMeters,
    &init, &reset, &set, &process, &processMono, &latency, &meter, &destroy,
};

} // namespace

const KernelDesc& ampForgeDesc() { return kDesc; }

} // namespace mixg::dsp
