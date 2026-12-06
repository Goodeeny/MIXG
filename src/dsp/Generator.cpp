#include "dsp/Generator.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace mixg::dsp {

namespace {

using namespace genparam;

constexpr float kPi = 3.14159265358979323846f;

// Простой xorshift32 PRNG — дёшево, детерминировано, без аллокаций.
struct Rng {
    uint32_t s = 0x1234567u;
    inline uint32_t next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
    // Равномерное [-1, 1).
    inline float bipolar() { return (static_cast<float>(next()) / 2147483648.0f) - 1.0f; }
};

// Фильтр розового шума Пола Келлета (−3 дБ/октава), 4 звена.
struct Pink {
    float b0 = 0, b1 = 0, b2 = 0, b3 = 0, b4 = 0, b5 = 0, b6 = 0;
    inline float tick(float white) {
        b0 = 0.99886f * b0 + white * 0.0555179f;
        b1 = 0.99332f * b1 + white * 0.0750759f;
        b2 = 0.96900f * b2 + white * 0.1538520f;
        b3 = 0.86650f * b3 + white * 0.3104856f;
        b4 = 0.55000f * b4 + white * 0.5329522f;
        b5 = -0.7616f * b5 - white * 0.0168980f;
        const float out = b0 + b1 + b2 + b3 + b4 + b5 + b6 + white * 0.5362f;
        b6 = white * 0.115926f;
        return out * 0.11f;   // нормировка ≈ ±1
    }
};

struct State {
    int sampleRate = 48000;

    // Уровни/вкл (линейные гейны, 0 при выключении).
    float whiteGain = 0.f;
    float pinkGain  = 0.f;
    float sineGain[kNumSines]   = { 0, 0, 0, 0 };
    float sinePhase[kNumSines]  = { 0, 0, 0, 0 };
    float sineInc[kNumSines]    = { 0, 0, 0, 0 };

    Rng  rng;
    Pink pink;
};

// Уровень слайдера (0..1) → амплитуда. Квадратичная кривая ощущается ровнее.
inline float levelToAmp(float level) {
    const float l = std::clamp(level, 0.f, 1.f);
    return l * l;
}

bool init(void* st, int sr) {
    auto& g = *static_cast<State*>(st);
    g.sampleRate = sr > 0 ? sr : 48000;
    g.rng.s = 0x9e3779b9u;
    for (int i = 0; i < kNumSines; ++i) { g.sinePhase[i] = 0.f; g.sineInc[i] = 0.f; }
    g.pink = Pink{};
    return true;
}

void destroy(void*) {}
void reset(void* st) {
    auto& g = *static_cast<State*>(st);
    for (int i = 0; i < kNumSines; ++i) g.sinePhase[i] = 0.f;
    g.pink = Pink{};
}

void set(void* st, const float* v, bool /*bypass*/) {
    auto& g = *static_cast<State*>(st);
    g.whiteGain = v[kWhiteOn] >= 0.5f ? levelToAmp(v[kWhiteLevel]) : 0.f;
    g.pinkGain  = v[kPinkOn]  >= 0.5f ? levelToAmp(v[kPinkLevel])  : 0.f;

    const float invSr = 1.f / static_cast<float>(g.sampleRate);
    for (int i = 0; i < kNumSines; ++i) {
        const int base = kSineBase + i * kSineStride;
        const float freq  = std::clamp(v[base + 0], 20.f, 20000.f);
        const bool  on    = v[base + 1] >= 0.5f;
        const float level = v[base + 2];
        g.sineGain[i] = on ? levelToAmp(level) : 0.f;
        g.sineInc[i]  = 2.f * kPi * freq * invSr;   // приращение фазы за сэмпл
    }
}

// Аддитивно: вход + сумма источников (insert-генератор).
void process(void* st, float* L, float* R, PFrames frames, const ScParams&) {
    auto& g = *static_cast<State*>(st);
    const int n = static_cast<int>(frames);

    const bool anySine = g.sineGain[0] > 0.f || g.sineGain[1] > 0.f ||
                         g.sineGain[2] > 0.f || g.sineGain[3] > 0.f;
    const bool any = g.whiteGain > 0.f || g.pinkGain > 0.f || anySine;

    for (int i = 0; i < n; ++i) {
        float mix = 0.f;
        if (g.whiteGain > 0.f) mix += g.rng.bipolar() * g.whiteGain;
        if (g.pinkGain  > 0.f) mix += g.pink.tick(g.rng.bipolar()) * g.pinkGain;
        if (anySine) {
            for (int s = 0; s < kNumSines; ++s) {
                if (g.sineGain[s] <= 0.f) continue;
                mix += std::sin(g.sinePhase[s]) * g.sineGain[s];
                g.sinePhase[s] += g.sineInc[s];
                if (g.sinePhase[s] >= 2.f * kPi) g.sinePhase[s] -= 2.f * kPi;
            }
        } else if (any) {
            // держим фазы на месте, если синусоиды выключены
        }
        L[i] += mix;
        R[i] += mix;
    }
}

void processMono(void* st, float* buf, PFrames frames, const ScParams& sc) {
    process(st, buf, buf, frames, sc);
}

int latency(const void*) { return 0; }
float meter(const void*, int) { return 0.f; }

const ParamDesc kParams[kNumParams] = {
    { "white_on",    0.f,     1.f,   0.f, 1, 0, ""   },
    { "white_level", 0.f,     1.f, 0.25f, 0, 0, ""   },
    { "pink_on",     0.f,     1.f,   0.f, 1, 0, ""   },
    { "pink_level",  0.f,     1.f, 0.25f, 0, 0, ""   },
    { "sine1_freq",  20.f, 20000.f, 1000.f, 0, 1, "Hz" },
    { "sine1_on",    0.f,     1.f,   0.f, 1, 0, ""   },
    { "sine1_level", 0.f,     1.f, 0.20f, 0, 0, ""   },
    { "sine2_freq",  20.f, 20000.f, 1000.f, 0, 1, "Hz" },
    { "sine2_on",    0.f,     1.f,   0.f, 1, 0, ""   },
    { "sine2_level", 0.f,     1.f, 0.20f, 0, 0, ""   },
    { "sine3_freq",  20.f, 20000.f, 1000.f, 0, 1, "Hz" },
    { "sine3_on",    0.f,     1.f,   0.f, 1, 0, ""   },
    { "sine3_level", 0.f,     1.f, 0.20f, 0, 0, ""   },
    { "sine4_freq",  20.f, 20000.f, 1000.f, 0, 1, "Hz" },
    { "sine4_on",    0.f,     1.f,   0.f, 1, 0, ""   },
    { "sine4_level", 0.f,     1.f, 0.20f, 0, 0, ""   },
};

const KernelDesc kDesc = {
    "gen",
    kNumParams,
    0,
    static_cast<uint32_t>(sizeof(State)),
    kParams,
    nullptr,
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

const KernelDesc& genDesc() { return kDesc; }

} // namespace mixg::dsp
