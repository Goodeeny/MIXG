#include "dsp/Delay.h"
#include "dsp/GlobalTempo.h"

#include <algorithm>
#include <cstring>
#include <new>

namespace mixg::dsp {
namespace {

using namespace delayparam;

constexpr float kMaxDelayMs = 2000.0f;

// Состояние: два независимых кольца L/R — одинаковое время, независимые данные.
struct Ring {
    float* buf  = nullptr;
    int    size = 0;
    int    write = 0;
};

struct State {
    int sampleRate = 48000;
    Ring L, R;

    float timeMs   = 0.0f;
    int   delaySmp = 0;
    int   sync     = 0;   // 1 — время от глобального темпа
    int   div      = 2;   // 0..4 = 1/1,1/2,1/4,1/8,1/16

    // crossfade при смене задержки без щелчка.
    int prevDelay = 0;
    int fadeLeft  = 0;
    int fadeLen   = 1;
};

inline int clampDelay(const State& s, int d) {
    if (d < 0) return 0;
    if (d >= s.L.size) return s.L.size - 1;
    return d;
}

// Пересчёт сэмплов задержки. Вызывается из set и из process (guard на изменение).
// latency() после set возвращает точное значение — это нужно компилятору PDC.
void refreshSamples(State& s) {
    float effMs = s.timeMs;
    if (s.sync) {
        const float bpm = tempoBpm();
        const float beatMs = 60000.0f / (bpm > 1.0f ? bpm : 120.0f);
        effMs = beatMs * beatDividerFactor(s.div);
    }
    const int want = clampDelay(
        s, static_cast<int>(effMs * 0.001f * static_cast<float>(s.sampleRate) + 0.5f));
    if (want == s.delaySmp) return;
    s.prevDelay = s.delaySmp;
    s.delaySmp  = want;
    s.fadeLen   = std::max(1, static_cast<int>(0.005f * static_cast<float>(s.sampleRate)));
    s.fadeLeft  = s.fadeLen;
}

bool initRing(Ring& r, int size) {
    if (size <= 0) return false;
    r.buf = new (std::nothrow) float[static_cast<size_t>(size)]();
    if (!r.buf) return false;
    std::memset(r.buf, 0, sizeof(float) * static_cast<size_t>(size));
    r.size  = size;
    r.write = 0;
    return true;
}

bool init(void* st, int sr) {
    auto& s = *static_cast<State*>(st);
    s.sampleRate = sr > 0 ? sr : 48000;
    const int maxSamples =
        static_cast<int>(kMaxDelayMs * 0.001f * static_cast<float>(s.sampleRate)) + 1;

    if (!initRing(s.L, maxSamples)) return false;
    if (!initRing(s.R, maxSamples)) return false;

    s.delaySmp  = 0;
    s.prevDelay = 0;
    s.fadeLeft  = 0;
    return true;
}

// Освобождение буферов задержки. Вызывается control-потоком.
void destroy(void* st) {
    auto& s = *static_cast<State*>(st);
    delete[] s.L.buf; s.L.buf = nullptr; s.L.size = 0;
    delete[] s.R.buf; s.R.buf = nullptr; s.R.size = 0;
}

void reset(void* st) {
    auto& s = *static_cast<State*>(st);
    s.L.write = s.R.write = 0;
    s.prevDelay = 0;
    s.fadeLeft  = 0;
    if (s.L.buf) std::memset(s.L.buf, 0, sizeof(float) * static_cast<size_t>(s.L.size));
    if (s.R.buf) std::memset(s.R.buf, 0, sizeof(float) * static_cast<size_t>(s.R.size));
}

void set(void* st, const float* v, bool /*bypass*/) {
    auto& s = *static_cast<State*>(st);
    s.timeMs = std::clamp(v[kTimeMs], 0.0f, kMaxDelayMs);
    s.sync   = (v[kSync] > 0.5f) ? 1 : 0;
    s.div    = static_cast<int>(std::clamp(v[kDiv], 0.f, 4.f) + 0.5f);
    refreshSamples(s);
}

inline void refresh(State& s) {
    refreshSamples(s);
}
// Прогон одного кольца с crossfade d1→d0; fadeLeft — общий на оба канала.
inline void runRing(Ring& r, float* x, int n, int d0, int d1,
                    int& fadeLeft, int fadeLen) noexcept {
    const int sz = r.size;
    int wr = r.write;
    float* buf = r.buf;
    for (int i = 0; i < n; ++i) {
        buf[wr] = x[i];

        auto readAt = [&](int d) -> float {
            int rd = wr - d;
            if (rd < 0) rd += sz;
            return buf[rd];
        };

        if (fadeLeft > 0) {
            const float t = static_cast<float>(fadeLen - fadeLeft) / static_cast<float>(fadeLen);
            x[i] = readAt(d1) * (1.0f - t) + readAt(d0) * t;
            --fadeLeft;
        } else {
            x[i] = readAt(d0);
        }

        if (++wr >= sz) wr = 0;
    }
    r.write = wr;
}

void process(void* st, float* L, float* R, PFrames frames, const ScParams&) {
    auto& s = *static_cast<State*>(st);
    if (!s.L.buf || !s.R.buf) return;
    refresh(s);

    const int n  = static_cast<int>(frames);
    const int d0 = s.delaySmp;
    const int d1 = s.prevDelay;

    int fl = s.fadeLeft;
    runRing(s.L, L, n, d0, d1, fl, s.fadeLen);
    runRing(s.R, R, n, d0, d1, fl, s.fadeLen);
    s.fadeLeft = fl;
}

int latency(const void* st) {
    return static_cast<const State*>(st)->delaySmp;
}

const ParamDesc kParams[kNumParams] = {
    { "time", 0.0f, kMaxDelayMs, 0.0f, 0, 1, "ms" },
    { "sync", 0.0f, 1.0f, 0.0f, 1, 0, "", "Синхронизация с темпом (tap)" },
    { "div",  0.0f, 4.0f, 2.0f, 1, 0, "", "Делитель: 1/1,1/2,1/4,1/8,1/16" },
};

// Моно-вариант: тот же буфер как L и R (стерео-линия не нужна).
void processMono(void* st, float* buf, PFrames frames, const ScParams& sc) {
    process(st, buf, buf, frames, sc);
}

const KernelDesc kDesc = {
    "delay",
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
    nullptr,
    &destroy,
};

} // namespace

const KernelDesc& delayDesc() { return kDesc; }

} // namespace mixg::dsp
