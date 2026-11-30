#include "dsp/Compressor.h"

#include <algorithm>
#include <cmath>

namespace mixg::dsp {

namespace {

using namespace compparam;

// Табличный log2: 4096-точечная таблица мантиссы [1,2) + exponent.
// Перевод огибающей в дБ идёт на каждом сэмпле — таблица в ~2x быстрее
// std::log2f, точность ~0.001 дБ.
struct Log2Lut {
    static constexpr int kBits = 12;
    static constexpr int kSize = 1 << kBits;
    float tab[kSize];

    Log2Lut() {
        for (int i = 0; i < kSize; ++i) {
            const float m = 1.0f + static_cast<float>(i) / static_cast<float>(kSize);
            tab[i] = std::log2(m);
        }
    }

    inline float log2(float x) const noexcept {
        int e;
        const float m = std::frexp(x, &e);          // x = m * 2^e, m in [0.5, 1)
        int i = static_cast<int>((m * 2.0f - 1.0f) * static_cast<float>(kSize));
        if (i < 0) i = 0;
        if (i >= kSize) i = kSize - 1;
        return tab[i] + static_cast<float>(e - 1);
    }
};

const Log2Lut& log2Lut() {
    static const Log2Lut lut;
    return lut;
}

struct State {
    int sampleRate = 48000;

    // Параметры.
    float threshDb  = -18.f;
    float ratio     = 4.f;
    float attackMs  = 5.f;
    float releaseMs = 80.f;
    float makeupDb  = 0.f;
    float kneeDb    = 6.f;
    float holdMs    = 0.f;

    // Производные (пересчёт только при изменении параметра).
    float atkCoef = 0.f, relCoef = 0.f;
    float makeupLin = 1.f;
    float holdSamples = 0.f;
    float slope = 0.f;
    float kneeH = 0.f;
    float cAtk = -1.f, cRel = -1.f, cMakeup = -1.f, cHold = -1.f;
    bool  valid = false;

    // Огибающая и hold.
    float env   = 0.f;
    float peak  = 0.f;
    float holdCounter = 0.f;

    // Sidechain key-фильтр.
    float kfB0 = 1.f, kfB1 = 0.f, kfB2 = 0.f, kfA1 = 0.f, kfA2 = 0.f;
    float kfZ1 = 0.f, kfZ2 = 0.f;
    float kfPrevFreq = -1.f, kfPrevQ = -1.f;
    int   kfPrevMode = -1;

    // Метры.
    float meterGr  = 0.f;
    float meterEnv = -120.f;
};

inline void updateKeyFilter(State& c, const ScParams& sc) {
    if (sc.keyMode == 0) {
        c.kfB0 = 1.f; c.kfB1 = c.kfB2 = c.kfA1 = c.kfA2 = 0.f;
        c.kfPrevMode = 0;
        return;
    }
    if (sc.keyFreq == c.kfPrevFreq && sc.keyQ == c.kfPrevQ && sc.keyMode == c.kfPrevMode) return;
    c.kfPrevFreq = sc.keyFreq; c.kfPrevQ = sc.keyQ; c.kfPrevMode = sc.keyMode;

    const float w0 = 2.f * 3.14159265358979f * sc.keyFreq / c.sampleRate;
    const float alpha = std::sin(w0) / (2.f * sc.keyQ);
    const float cw = std::cos(w0);
    float b0, b1, b2;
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
    c.kfB0 = b0 / a0; c.kfB1 = b1 / a0; c.kfB2 = b2 / a0;
    c.kfA1 = a1 / a0; c.kfA2 = a2 / a0;
}

inline void refreshDerived(State& c) {
    if (!c.valid || c.attackMs != c.cAtk) {
        c.cAtk = c.attackMs;
        c.atkCoef = std::exp(-1.f / (std::max(0.1f, c.attackMs) * 0.001f * c.sampleRate));
    }
    if (!c.valid || c.releaseMs != c.cRel) {
        c.cRel = c.releaseMs;
        c.relCoef = std::exp(-1.f / (std::max(1.f, c.releaseMs) * 0.001f * c.sampleRate));
    }
    if (!c.valid || c.makeupDb != c.cMakeup) {
        c.cMakeup = c.makeupDb;
        c.makeupLin = std::pow(10.f, c.makeupDb * 0.05f);
    }
    if (!c.valid || c.holdMs != c.cHold) {
        c.cHold = c.holdMs;
        c.holdSamples = c.holdMs * 0.001f * c.sampleRate;
    }
    c.slope = 1.f - 1.f / std::max(1.f, c.ratio);
    c.kneeH = c.kneeDb * 0.5f;
    c.valid = true;
}

bool init(void* st, int sr) {
    auto& c = *static_cast<State*>(st);
    c.sampleRate = sr > 0 ? sr : 48000;
    c.env = 0.f; c.peak = 0.f; c.holdCounter = 0.f;
    c.valid = false;
    c.kfPrevFreq = -1.f;
    refreshDerived(c);
    return true;
}

void reset(void* st) {
    auto& c = *static_cast<State*>(st);
    c.env = 0.f; c.peak = 0.f; c.holdCounter = 0.f;
    c.kfZ1 = c.kfZ2 = 0.f;
}

void set(void* st, const float* v, bool /*bypass*/) {
    auto& c = *static_cast<State*>(st);
    c.threshDb  = std::clamp(v[kThreshold], -60.f, 0.f);
    c.ratio     = std::clamp(v[kRatio], 1.f, 20.f);
    c.attackMs  = std::clamp(v[kAttack], 0.1f, 100.f);
    c.releaseMs = std::clamp(v[kRelease], 10.f, 2000.f);
    c.makeupDb  = std::clamp(v[kMakeup], 0.f, 24.f);
    c.kneeDb    = std::clamp(v[kKnee], 0.f, 24.f);
    c.holdMs    = std::clamp(v[kHold], 0.f, 1000.f);
    refreshDerived(c);
}

void process(void* st, float* L, float* R, PFrames frames, const ScParams& sc) {
    auto& c = *static_cast<State*>(st);
    refreshDerived(c);
    const int n = static_cast<int>(frames);

    const float thresh      = c.threshDb;
    const float relCoef     = c.relCoef;
    const float makeup      = c.makeupLin;
    const float slope       = c.slope;
    const float kneeH       = c.kneeH;
    const float knee        = std::max(c.kneeDb, 1e-3f);
    const float holdSamples = c.holdSamples;

    const bool useSc = sc.active && sc.buffer != nullptr;
    if (useSc) updateKeyFilter(c, sc);

    static constexpr float kLog10_2 = 0.30102999566f;
    const Log2Lut& lut = log2Lut();

    float blockPeakGr = 0.f;

    for (int i = 0; i < n; ++i) {
        float key;
        if (useSc) {
            float k = sc.buffer[i];
            if (sc.keyMode != 0) {
                const float y = c.kfB0 * k + c.kfZ1;
                c.kfZ1 = c.kfB1 * k - c.kfA1 * y + c.kfZ2;
                c.kfZ2 = c.kfB2 * k - c.kfA2 * y;
                k = y;
            }
            key = std::fabs(k);
        } else {
            key = std::fabs((L[i] + R[i]) * 0.5f);
        }

        // Огибающая: мгновенная атака (key > env), спад по release.
        // Пиковый детектор — на плато env в точности равно пику входа.
        if (key > c.env) c.env = key;
        else             c.env = relCoef * c.env + (1.f - relCoef) * key;

        // Hold: держим ПИК огибающей перед спадом.
        // peak хранит максимум env; holdCounter сбрасывается на новом пике
        // и тикает вниз все остальные сэмплы.
        if (c.env >= c.peak) {
            c.peak = c.env;
            c.holdCounter = holdSamples;
        } else if (c.holdCounter > 0.f) {
            c.holdCounter -= 1.f;
        }
        // Во время hold огибающая не падает ниже пика.
        const float detect = (c.holdCounter > 0.f && c.peak > c.env) ? c.peak : c.env;

        const float envDb  = detect > 1e-9f ? 20.f * lut.log2(detect) * kLog10_2 : -120.f;
        const float overDb = envDb - thresh;

        // Soft-knee: квадратичная кривая в зоне ±knee/2; при knee = 0 —
        // обычная линейная зависимость.
        float grDb = 0.f;
        if (kneeH <= 0.f) {
            if (overDb > 0.f) grDb = overDb * slope;
        } else if (overDb > kneeH) {
            grDb = (overDb - kneeH) * slope;
        } else if (overDb > -kneeH) {
            const float x = overDb + kneeH;
            grDb = (x * x) / (2.f * knee) * slope;
        }
        if (grDb < 0.f)  grDb = 0.f;
        if (grDb > 60.f) grDb = 60.f;

        const float gain = std::pow(10.f, -grDb * 0.05f) * makeup;
        L[i] *= gain;
        R[i] *= gain;

        if (grDb > blockPeakGr) blockPeakGr = grDb;
    }

    c.meterGr  = blockPeakGr;
    c.meterEnv = c.env > 1e-9f ? 20.f * lut.log2(c.env) * kLog10_2 : -120.f;
}

int latency(const void*) { return 0; }

float meter(const void* st, int idx) {
    const auto& c = *static_cast<const State*>(st);
    switch (idx) {
        case kMeterGr:  return c.meterGr;
        case kMeterEnv: return c.meterEnv;
        default:        return 0.f;
    }
}

const ParamDesc kParams[kNumParams] = {
    { "threshold", -60.f,   0.f, -18.f, 0, 0, "dB" },
    { "ratio",       1.f,  20.f,   4.f, 0, 1, ":"  },
    { "attack",      0.1f,100.f,   5.f, 0, 1, "ms" },
    { "release",    10.f, 2000.f, 80.f, 0, 1, "ms" },
    { "makeup",      0.f,  24.f,   0.f, 0, 0, "dB" },
    { "knee",        0.f,  24.f,   6.f, 0, 0, "dB" },
    { "hold",        0.f,1000.f,   0.f, 0, 0, "ms" },
};

const MeterDesc kMeters[2] = {
    { "gain_reduction", "dB" },
    { "envelope",       "dB" },
};

const KernelDesc kDesc = {
    "comp",
    kNumParams,
    2,
    static_cast<uint32_t>(sizeof(State)),
    kParams,
    kMeters,
    &init,
    &reset,
    &set,
    &process,
    &latency,
    &meter,
};

} // namespace

const KernelDesc& compDesc() { return kDesc; }

} // namespace mixg::dsp
