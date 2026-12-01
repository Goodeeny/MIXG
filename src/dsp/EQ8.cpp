#include "dsp/EQ8.h"

#include <algorithm>
#include <cmath>

namespace mixg::dsp {

namespace {

using namespace eq8param;

constexpr float kPi = 3.14159265358979f;

// Дефолтные частоты полос (как в livemixer).
constexpr float kDefaultFreqs[kBands] = { 60.f, 150.f, 400.f, 1000.f, 2500.f, 5000.f, 8000.f, 12000.f };

struct Biquad {
    float b0 = 1.f, b1 = 0.f, b2 = 0.f, a1 = 0.f, a2 = 0.f;
    float z1L = 0.f, z2L = 0.f, z1R = 0.f, z2R = 0.f;

    // RBJ cookbook для всех типов.
    void setCoeffs(int type, float sr, float freq, float gainDb, float q) noexcept {
        freq = std::clamp(freq, 10.f, sr * 0.49f);
        q    = std::max(q, 0.05f);
        const float A  = std::pow(10.f, gainDb / 40.f);
        const float w0 = 2.f * kPi * freq / sr;
        const float cw = std::cos(w0);
        const float sw = std::sin(w0);
        const float alpha = sw / (2.f * q);

        float bb0, bb1, bb2, aa0, aa1, aa2;
        switch (type) {
            case kTLowShelf: {
                const float sq = 2.f * std::sqrt(A) * alpha;
                aa0 = (A + 1.f) + (A - 1.f) * cw + sq;
                aa1 = -2.f * ((A - 1.f) + (A + 1.f) * cw);
                aa2 = (A + 1.f) + (A - 1.f) * cw - sq;
                bb0 = A * ((A + 1.f) - (A - 1.f) * cw + sq);
                bb1 = 2.f * A * ((A - 1.f) - (A + 1.f) * cw);
                bb2 = A * ((A + 1.f) - (A - 1.f) * cw - sq);
            } break;
            case kTHighShelf: {
                const float sq = 2.f * std::sqrt(A) * alpha;
                aa0 = (A + 1.f) - (A - 1.f) * cw + sq;
                aa1 = 2.f * ((A - 1.f) - (A + 1.f) * cw);
                aa2 = (A + 1.f) - (A - 1.f) * cw - sq;
                bb0 = A * ((A + 1.f) + (A - 1.f) * cw + sq);
                bb1 = -2.f * A * ((A - 1.f) + (A + 1.f) * cw);
                bb2 = A * ((A + 1.f) + (A - 1.f) * cw - sq);
            } break;
            case kTHighPass: {   // 2nd-order HPF
                aa0 = 1.f + alpha; aa1 = -2.f * cw; aa2 = 1.f - alpha;
                bb0 = (1.f + cw) * 0.5f; bb1 = -(1.f + cw); bb2 = bb0;
            } break;
            case kTLowPass: {    // 2nd-order LPF
                aa0 = 1.f + alpha; aa1 = -2.f * cw; aa2 = 1.f - alpha;
                bb0 = (1.f - cw) * 0.5f; bb1 = 1.f - cw; bb2 = bb0;
            } break;
            case kTNotch: {
                aa0 = 1.f + alpha; aa1 = -2.f * cw; aa2 = 1.f - alpha;
                bb0 = 1.f; bb1 = -2.f * cw; bb2 = 1.f;
            } break;
            case kTAllPass: {
                aa0 = 1.f + alpha; aa1 = -2.f * cw; aa2 = 1.f - alpha;
                bb0 = 1.f - alpha; bb1 = -2.f * cw; bb2 = 1.f + alpha;
            } break;
            case kTPeak:
            default: {           // bell
                aa0 = 1.f + alpha / A; aa1 = -2.f * cw; aa2 = 1.f - alpha / A;
                bb0 = 1.f + alpha * A; bb1 = -2.f * cw; bb2 = 1.f - alpha * A;
            } break;
        }
        const float inv = 1.f / aa0;
        b0 = bb0 * inv; b1 = bb1 * inv; b2 = bb2 * inv;
        a1 = aa1 * inv; a2 = aa2 * inv;
    }

    // 1-й порядок (второй каскад для 18 dB/oct).
    void setFirstOrder(int type, float sr, float freq) noexcept {
        freq = std::clamp(freq, 10.f, sr * 0.49f);
        const float w0 = 2.f * kPi * freq / sr;
        const float cw = std::cos(w0), sw = std::sin(w0);
        const float K  = sw / (1.f + cw);        // tan(w0/2)
        const float a0 = 1.f + K;
        if (type == kTHighPass) {                // 1st-order HPF
            b0 = 1.f / a0; b1 = -1.f / a0; b2 = 0.f;
            a1 = (K - 1.f) / a0; a2 = 0.f;
        } else {                                 // 1st-order LPF
            b0 = K / a0; b1 = K / a0; b2 = 0.f;
            a1 = (K - 1.f) / a0; a2 = 0.f;
        }
    }

    // Истинный band-pass (RBJ, постоянная пиковая передача).
    // Ключевое для динамической полосы: peak с gain=0 вырождается в notch и
    // НЕ изолирует полосу (вне полосы передача = 1), а band-pass изолирует.
    void setBandPass(float sr, float freq, float q) noexcept {
        freq = std::clamp(freq, 10.f, sr * 0.49f);
        q    = std::max(q, 0.05f);
        const float w0 = 2.f * kPi * freq / sr;
        const float cw = std::cos(w0);
        const float alpha = std::sin(w0) / (2.f * q);
        const float a0 = 1.f + alpha;
        b0 = alpha / a0; b1 = 0.f; b2 = -alpha / a0;
        a1 = -2.f * cw / a0; a2 = (1.f - alpha) / a0;
    }

    inline float runL(float x) noexcept {
        const float y = b0 * x + z1L;
        z1L = b1 * x - a1 * y + z2L;
        z2L = b2 * x - a2 * y;
        return y;
    }
    inline float runR(float x) noexcept {
        const float y = b0 * x + z1R;
        z1R = b1 * x - a1 * y + z2R;
        z2R = b2 * x - a2 * y;
        return y;
    }
    void clearState() noexcept { z1L = z2L = z1R = z2R = 0.f; }
};

struct State {
    int sampleRate = 48000;

    // --- 8 статических полос ---
    float   freq[kBands];
    float   gain[kBands];
    float   q[kBands];
    uint8_t type[kBands];
    uint8_t enabled[kBands];
    uint8_t order[kBands];

    Biquad  band[kBands];
    Biquad  cutExtra[kBands];    // второй каскад HP/LP при order > 0

    // кэш применённых значений
    float   appliedFreq[kBands];
    float   appliedGain[kBands];
    float   appliedQ[kBands];
    uint8_t appliedType[kBands];
    uint8_t appliedOrder[kBands];
    bool    flat[kBands];        // полоса = тождество (пропускаем)
    uint8_t resetFlag[kBands];   // запрос сброса z-состояния
    bool    coeffsValid;

    // --- динамическая полоса ---
    float   dFreq, dGain, dQ;
    uint8_t dEnabled;
    float   dThr, dRatio, dAtk, dRel, dRange, dHold;
    uint8_t dMode;

    Biquad  dynBand;
    float   dynEnv;
    float   dynHoldMs;
    float   dynGrDb;
    float   dynAtkCoef, dynRelCoef;
    float   dynAppliedAtk, dynAppliedRel;
    bool    dynCoeffsValid;
    float   appliedDFreq, appliedDGain, appliedDQ;

    // sidechain key-фильтр
    float   kfB0, kfB1, kfB2, kfA1, kfA2;
    float   kfZ1, kfZ2;
    float   kfPrevFreq, kfPrevQ;
    int     kfPrevMode;
};

inline void refreshCoeffs(State& e) noexcept {
    const float sr = static_cast<float>(e.sampleRate);

    for (int b = 0; b < kBands; ++b) {
        const float   f   = e.freq[b];
        const float   g   = e.gain[b];
        const float   q   = e.q[b];
        const uint8_t t   = e.type[b];
        const uint8_t ord = e.order[b];
        const bool same = e.appliedFreq[b] == f && e.appliedGain[b] == g &&
                          e.appliedQ[b] == q && e.appliedType[b] == t &&
                          e.appliedOrder[b] == ord;
        if (same && e.coeffsValid) continue;

        e.band[b].setCoeffs(t, sr, f, g, q);
        // Peak/Shelf при gain=0 — тождественный фильтр; cut/notch/allpass — нет.
        const bool gainZero = std::fabs(g) < 1e-4f;
        e.flat[b] = gainZero && (t == kTPeak || t == kTLowShelf || t == kTHighShelf);
        if (t == kTHighPass || t == kTLowPass) {
            if (ord == 1)      e.cutExtra[b].setFirstOrder(t, sr, f);              // 18 dB/oct
            else if (ord >= 2) e.cutExtra[b].setCoeffs(t, sr, f, g, 0.5412f);      // 24 dB/oct (Butterworth)
        }
        e.appliedFreq[b] = f;  e.appliedGain[b] = g;
        e.appliedQ[b] = q;     e.appliedType[b] = t;
        e.appliedOrder[b] = ord;
    }
    e.coeffsValid = true;

    const float df = e.dFreq, dg = e.dGain, dq = e.dQ;
    if (!e.dynCoeffsValid || df != e.appliedDFreq || dg != e.appliedDGain || dq != e.appliedDQ) {
        // Полоса ВСЕГДА считается как band-pass (чистая изоляция полосы).
        // Усиление применяется снаружи как band*(10^(g/20)-1) — иначе двойной учёт.
        e.dynBand.setBandPass(sr, df, dq);
        e.appliedDFreq = df; e.appliedDGain = dg; e.appliedDQ = dq;
        e.dynCoeffsValid = true;
    }
    if (e.dAtk != e.dynAppliedAtk) {
        e.dynAppliedAtk = e.dAtk;
        e.dynAtkCoef = std::exp(-1.f / std::max(0.1f, e.dAtk * 0.001f * sr));
    }
    if (e.dRel != e.dynAppliedRel) {
        e.dynAppliedRel = e.dRel;
        e.dynRelCoef = std::exp(-1.f / std::max(1.0f, e.dRel * 0.001f * sr));
    }
}

inline void updateKeyFilter(State& e, const ScParams& sc) noexcept {
    if (sc.keyMode == 0) {
        e.kfB0 = 1.f; e.kfB1 = e.kfB2 = e.kfA1 = e.kfA2 = 0.f;
        e.kfPrevMode = 0;
        return;
    }
    if (sc.keyFreq == e.kfPrevFreq && sc.keyQ == e.kfPrevQ && sc.keyMode == e.kfPrevMode) return;
    e.kfPrevFreq = sc.keyFreq; e.kfPrevQ = sc.keyQ; e.kfPrevMode = sc.keyMode;

    const float sr = static_cast<float>(e.sampleRate);
    const float w0 = 2.f * kPi * sc.keyFreq / sr;
    const float alpha = std::sin(w0) / (2.f * sc.keyQ);
    const float cw = std::cos(w0);
    float b0 = 1.f, b1 = 0.f, b2 = 0.f;
    if (sc.keyMode == 1) {          // BP
        b0 = alpha; b1 = 0.f; b2 = -alpha;
    } else if (sc.keyMode == 2) {   // LP
        b0 = (1.f - cw) * 0.5f; b1 = 1.f - cw; b2 = b0;
    } else {                        // HP
        b0 = (1.f + cw) * 0.5f; b1 = -(1.f + cw); b2 = b0;
    }
    const float a0 = 1.f + alpha;
    const float a1 = -2.f * cw;
    const float a2 = 1.f - alpha;
    e.kfB0 = b0 / a0; e.kfB1 = b1 / a0; e.kfB2 = b2 / a0;
    e.kfA1 = a1 / a0; e.kfA2 = a2 / a0;
}

// --- Контракт ядра ---

bool init(void* st, int sr) {
    auto& e = *static_cast<State*>(st);
    e.sampleRate = sr > 0 ? sr : 48000;
    for (int i = 0; i < kBands; ++i) {
        e.freq[i]    = kDefaultFreqs[i];
        e.gain[i]    = 0.f;
        e.q[i]       = 0.7f;
        e.type[i]    = kTPeak;
        e.enabled[i] = 1;
        e.order[i]   = 0;
        e.appliedFreq[i] = -1.f; // принудить пересчёт
        e.flat[i] = false;
        e.resetFlag[i] = 0;
        e.band[i].clearState();
        e.cutExtra[i].clearState();
    }
    e.coeffsValid = false;

    e.dFreq = 2000.f; e.dGain = 0.f; e.dQ = 1.f; e.dEnabled = 0;
    e.dThr = -30.f; e.dRatio = 4.f; e.dAtk = 10.f; e.dRel = 100.f;
    e.dRange = 12.f; e.dMode = 0; e.dHold = 30.f;
    e.dynBand.clearState();
    e.dynEnv = 0.f; e.dynGrDb = 0.f;
    e.dynAppliedAtk = e.dynAppliedRel = -1.f;
    e.dynHoldMs = 0.f;
    e.dynCoeffsValid = false;
    e.appliedDFreq = -1.f;

    e.kfB0 = 1.f; e.kfB1 = e.kfB2 = e.kfA1 = e.kfA2 = 0.f;
    e.kfZ1 = e.kfZ2 = 0.f;
    e.kfPrevFreq = -1.f; e.kfPrevQ = -1.f; e.kfPrevMode = -1;

    refreshCoeffs(e);
    return true;
}

// Ядро не выделяет память в init — освобождать нечего.
void destroy(void*) {}

void reset(void* st) {
    auto& e = *static_cast<State*>(st);
    for (int i = 0; i < kBands; ++i) { e.band[i].clearState(); e.cutExtra[i].clearState(); }
    e.dynBand.clearState();
    e.dynEnv = 0.f; e.dynGrDb = 0.f; e.dynHoldMs = 0.f;
    e.kfZ1 = e.kfZ2 = 0.f;
}

void set(void* st, const float* v, bool /*bypass*/) {
    auto& e = *static_cast<State*>(st);

    for (int b = 0; b < kBands; ++b) {
        const float* p = v + b * kStride;
        const float nf = std::clamp(p[kFreq], 10.f, 20000.f);
        const float ng = std::clamp(p[kGain], -24.f, 24.f);
        const float nq = std::clamp(p[kQ], 0.05f, 20.f);
        const uint8_t nt = static_cast<uint8_t>(std::clamp<int>(static_cast<int>(p[kType] + 0.5f), 0, 6));
        const uint8_t ne = p[kEnabled] >= 0.5f ? 1 : 0;
        const uint8_t no = static_cast<uint8_t>(std::clamp<int>(static_cast<int>(p[kOrder] + 0.5f), 0, 2));

        if (nt != e.type[b] || no != e.order[b]) e.resetFlag[b] = 1;
        if (ne && !e.enabled[b])                 e.resetFlag[b] = 1;
        e.freq[b] = nf; e.gain[b] = ng; e.q[b] = nq;
        e.type[b] = nt; e.enabled[b] = ne; e.order[b] = no;
    }

    const float* d = v + kDynBase;
    e.dFreq    = std::clamp(d[kDFreq], 20.f, 20000.f);
    e.dGain    = std::clamp(d[kDGain], -24.f, 24.f);
    e.dQ       = std::clamp(d[kDQ], 0.1f, 20.f);
    e.dEnabled = d[kDEnabled] >= 0.5f ? 1 : 0;
    e.dThr     = std::clamp(d[kDThr], -80.f, 0.f);
    e.dRatio   = std::clamp(d[kDRatio], 0.25f, 20.f);
    e.dAtk     = std::clamp(d[kDAtk], 0.1f, 200.f);
    e.dRel     = std::clamp(d[kDRel], 5.f, 2000.f);
    e.dRange   = std::clamp(d[kDRange], 0.f, 36.f);
    e.dMode    = d[kDMode] >= 0.5f ? 1 : 0;
    e.dHold    = std::clamp(d[kDHold], 0.f, 1000.f);

    refreshCoeffs(e);
}

void process(void* st, float* L, float* R, PFrames frames, const ScParams& sc) {
    auto& e = *static_cast<State*>(st);
    refreshCoeffs(e);
    const int n = static_cast<int>(frames);

    // --- 8 статических полос ---
    for (int b = 0; b < kBands; ++b) {
        if (!e.enabled[b]) continue;

        if (e.resetFlag[b]) {
            e.resetFlag[b] = 0;
            e.band[b].clearState();
            e.cutExtra[b].clearState();
        }

        // Пустая полоса не меняет сигнал: пропускаем, но прокачиваем z-состояние,
        // чтобы при возврате усиления не было ступеньки.
        if (e.flat[b]) {
            Biquad& bq = e.band[b];
            for (int i = 0; i < n; ++i) {
                bq.z2L = bq.z1L; bq.z1L = L[i];
                bq.z2R = bq.z1R; bq.z1R = R[i];
            }
            continue;
        }

        Biquad& bq = e.band[b];
        for (int i = 0; i < n; ++i) {
            L[i] = bq.runL(L[i]);
            R[i] = bq.runR(R[i]);
        }
        const uint8_t t   = e.type[b];
        const uint8_t ord = e.order[b];
        if (ord > 0 && (t == kTHighPass || t == kTLowPass)) {
            Biquad& bx = e.cutExtra[b];
            for (int i = 0; i < n; ++i) {
                L[i] = bx.runL(L[i]);
                R[i] = bx.runR(R[i]);
            }
        }
    }

    // --- 9-я: динамическая полоса (параллельный band-gain) ---
    const float dGainDb  = e.dGain;
    const float range    = e.dRange;
    const float ratio    = e.dRatio;
    const float slope    = (ratio > 1.f) ? (1.f - 1.f / ratio) : 0.f;
    const bool  dynOn    = e.dEnabled != 0;
    const bool  dynActive = dynOn && range > 1e-3f;
    const float gStatic  = std::pow(10.f, dGainDb / 20.f) - 1.f;

    if (!dynActive) {
        // Без динамики и без статического усиления вклад полосы = 0.
        if (std::fabs(gStatic) < 1e-6f) {
            e.dynGrDb = 0.f;
            return;
        }
        for (int i = 0; i < n; ++i) {
            const float xL = L[i], xR = R[i];
            const float bL = e.dynBand.runL(xL);   // изолированная полоса
            const float bR = e.dynBand.runR(xR);
            L[i] = xL + bL * gStatic;
            R[i] = xR + bR * gStatic;
        }
        e.dynGrDb = 0.f;
        return;
    }

    const float thresh  = e.dThr;
    const bool  useSc   = sc.active && sc.buffer != nullptr;
    const float atkC    = e.dynAtkCoef;
    const float relC    = e.dynRelCoef;
    const float holdMs  = e.dHold;
    const float holdInc = 1000.f * static_cast<float>(frames) / static_cast<float>(e.sampleRate);
    if (useSc) updateKeyFilter(e, sc);

    for (int i = 0; i < n; ++i) {
        const float xL = L[i], xR = R[i];
        const float bL = e.dynBand.runL(xL);
        const float bR = e.dynBand.runR(xR);

        // Уровень ключа: внешний SC или «что слышно в полосе».
        float lvl;
        if (useSc) {
            float k = sc.buffer[i];
            if (sc.keyMode != 0) {
                const float y = e.kfB0 * k + e.kfZ1;
                e.kfZ1 = e.kfB1 * k - e.kfA1 * y + e.kfZ2;
                e.kfZ2 = e.kfB2 * k - e.kfA2 * y;
                k = y;
            }
            lvl = std::fabs(k);
        } else {
            lvl = std::max(std::fabs(xL + bL * gStatic), std::fabs(xR + bR * gStatic));
        }

        // Огибающая: attack → hold → release.
        if (lvl > e.dynEnv) {
            e.dynEnv = atkC * e.dynEnv + (1.f - atkC) * lvl;
            e.dynHoldMs = holdMs;
        } else if (e.dynHoldMs > 0.f) {
            e.dynHoldMs -= holdInc;
        } else {
            e.dynEnv = relC * e.dynEnv + (1.f - relC) * lvl;
        }

        // Подавление: превышение × (1 − 1/Ratio), не больше Range.
        const float envDb   = e.dynEnv > 1e-9f ? 20.f * std::log10(e.dynEnv) : -120.f;
        const float overDb  = envDb - thresh;
        const float targetDb = (overDb > 0.f) ? std::max(-range, -(overDb * slope)) : 0.f;

        float gr = e.dynGrDb;
        const float c = (targetDb < gr) ? atkC : relC;
        gr = c * gr + (1.f - c) * targetDb;
        e.dynGrDb = gr;

        const float gDyn = std::pow(10.f, (dGainDb + gr) / 20.f) - 1.f;
        L[i] = xL + bL * gDyn;
        R[i] = xR + bR * gDyn;
    }
}

int latency(const void*) { return 0; }

float meter(const void* st, int idx) {
    const auto& e = *static_cast<const State*>(st);
    if (idx == kMeterGr) return e.dynGrDb;
    return 0.f;
}

// --- Дескриптор ---

const ParamDesc kParams[kNumParams] = {
    // Полоса 1
    { "freq1", 20.f, 20000.f, kDefaultFreqs[0], 0, 1, "Hz" }, { "gain1", -24.f, 24.f, 0.f, 0, 0, "dB" },
    { "q1", 0.05f, 20.f, 0.7f, 0, 1, "" }, { "type1", 0.f, 6.f, 0.f, 1, 0, "" },
    { "enabled1", 0.f, 1.f, 1.f, 1, 0, "" }, { "order1", 0.f, 2.f, 0.f, 1, 0, "" },
    // Полоса 2
    { "freq2", 20.f, 20000.f, kDefaultFreqs[1], 0, 1, "Hz" }, { "gain2", -24.f, 24.f, 0.f, 0, 0, "dB" },
    { "q2", 0.05f, 20.f, 0.7f, 0, 1, "" }, { "type2", 0.f, 6.f, 0.f, 1, 0, "" },
    { "enabled2", 0.f, 1.f, 1.f, 1, 0, "" }, { "order2", 0.f, 2.f, 0.f, 1, 0, "" },
    // Полоса 3
    { "freq3", 20.f, 20000.f, kDefaultFreqs[2], 0, 1, "Hz" }, { "gain3", -24.f, 24.f, 0.f, 0, 0, "dB" },
    { "q3", 0.05f, 20.f, 0.7f, 0, 1, "" }, { "type3", 0.f, 6.f, 0.f, 1, 0, "" },
    { "enabled3", 0.f, 1.f, 1.f, 1, 0, "" }, { "order3", 0.f, 2.f, 0.f, 1, 0, "" },
    // Полоса 4
    { "freq4", 20.f, 20000.f, kDefaultFreqs[3], 0, 1, "Hz" }, { "gain4", -24.f, 24.f, 0.f, 0, 0, "dB" },
    { "q4", 0.05f, 20.f, 0.7f, 0, 1, "" }, { "type4", 0.f, 6.f, 0.f, 1, 0, "" },
    { "enabled4", 0.f, 1.f, 1.f, 1, 0, "" }, { "order4", 0.f, 2.f, 0.f, 1, 0, "" },
    // Полоса 5
    { "freq5", 20.f, 20000.f, kDefaultFreqs[4], 0, 1, "Hz" }, { "gain5", -24.f, 24.f, 0.f, 0, 0, "dB" },
    { "q5", 0.05f, 20.f, 0.7f, 0, 1, "" }, { "type5", 0.f, 6.f, 0.f, 1, 0, "" },
    { "enabled5", 0.f, 1.f, 1.f, 1, 0, "" }, { "order5", 0.f, 2.f, 0.f, 1, 0, "" },
    // Полоса 6
    { "freq6", 20.f, 20000.f, kDefaultFreqs[5], 0, 1, "Hz" }, { "gain6", -24.f, 24.f, 0.f, 0, 0, "dB" },
    { "q6", 0.05f, 20.f, 0.7f, 0, 1, "" }, { "type6", 0.f, 6.f, 0.f, 1, 0, "" },
    { "enabled6", 0.f, 1.f, 1.f, 1, 0, "" }, { "order6", 0.f, 2.f, 0.f, 1, 0, "" },
    // Полоса 7
    { "freq7", 20.f, 20000.f, kDefaultFreqs[6], 0, 1, "Hz" }, { "gain7", -24.f, 24.f, 0.f, 0, 0, "dB" },
    { "q7", 0.05f, 20.f, 0.7f, 0, 1, "" }, { "type7", 0.f, 6.f, 0.f, 1, 0, "" },
    { "enabled7", 0.f, 1.f, 1.f, 1, 0, "" }, { "order7", 0.f, 2.f, 0.f, 1, 0, "" },
    // Полоса 8
    { "freq8", 20.f, 20000.f, kDefaultFreqs[7], 0, 1, "Hz" }, { "gain8", -24.f, 24.f, 0.f, 0, 0, "dB" },
    { "q8", 0.05f, 20.f, 0.7f, 0, 1, "" }, { "type8", 0.f, 6.f, 0.f, 1, 0, "" },
    { "enabled8", 0.f, 1.f, 1.f, 1, 0, "" }, { "order8", 0.f, 2.f, 0.f, 1, 0, "" },
    // Динамическая полоса (id 48..58)
    { "dyn_freq",    20.f, 20000.f, 2000.f, 0, 1, "Hz" },
    { "dyn_gain",   -24.f,    24.f,    0.f, 0, 0, "dB" },
    { "dyn_q",       0.1f,   20.f,    1.f, 0, 1, ""   },
    { "dyn_enabled", 0.f,     1.f,    0.f, 1, 0, ""   },
    { "dyn_threshold", -80.f,  0.f,  -30.f, 0, 0, "dB" },
    { "dyn_ratio",   0.25f,  20.f,    4.f, 0, 1, ":"    },
    { "dyn_attack",  0.1f,  200.f,   10.f, 0, 1, "ms" },
    { "dyn_release", 5.f,  2000.f,  100.f, 0, 1, "ms" },
    { "dyn_range",   0.f,    36.f,   12.f, 0, 0, "dB" },
    { "dyn_mode",    0.f,     1.f,    0.f, 1, 0, ""   },
    { "dyn_hold",    0.f,  1000.f,   30.f, 0, 0, "ms" },
};

const MeterDesc kMeters[1] = {
    { "dyn_gain_reduction", "dB" },
};

const KernelDesc kDesc = {
    "eq8",
    kNumParams,
    1,
    static_cast<uint32_t>(sizeof(State)),
    kParams,
    kMeters,
    &init,
    &reset,
    &set,
    &process,
    &latency,
    &meter,
    &destroy,
};

} // namespace

const KernelDesc& eq8Desc() { return kDesc; }

} // namespace mixg::dsp
