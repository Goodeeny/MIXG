#include "dsp/DelayFx.h"
#include "dsp/GlobalTempo.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>

namespace mixg::dsp {
namespace {

using namespace delayfxparam;

constexpr float kMaxDelayMs = 2000.0f;

// Кольцевая линия с дробным чтением (линейная интерполяция).
struct Line {
    float* buf = nullptr;
    int    cap = 0;
    int    write = 0;
    float  lpState = 0.f;   // демпфирующий one-pole в петле

    bool alloc(int n) {
        buf = new (std::nothrow) float[static_cast<size_t>(n)];
        if (!buf) return false;
        std::memset(buf, 0, sizeof(float) * static_cast<size_t>(n));
        cap = n; write = 0; lpState = 0.f;
        return true;
    }
    void release() { delete[] buf; buf = nullptr; cap = 0; }

    inline float readF(float d) const noexcept {
        int di = static_cast<int>(d);
        const float frac = d - static_cast<float>(di);
        int r0 = write - di;  while (r0 < 0) r0 += cap;
        int r1 = r0 - 1;      if (r1 < 0) r1 += cap;
        return buf[r0] + (buf[r1] - buf[r0]) * frac;
    }
    inline void push(float x) noexcept {
        buf[write] = x;
        if (++write >= cap) write = 0;
    }
};

struct State {
    int sampleRate = 48000;
    Line L, R;

    float timeMs   = 300.f;
    float feedback = 0.3f;
    float mix      = 0.3f;
    int   mode     = 0;
    float damp     = 0.f;   // 0..1
    float width    = 1.f;
    int   sync     = 0;     // 1 — время от глобального темпа (tap-tempo)
    int   div      = 2;     // 0..4 = 1/1,1/2,1/4,1/8,1/16

    float delaySmp = 0.f;   // дробное время
    float dampCoef = 0.f;

    // crossfade при смене времени (без щелчка).
    float prevDelaySmp = 0.f;
    int   fadeLeft = 0, fadeLen = 1;
};

inline float clampDelay(const State& s, float d) {
    const float maxD = static_cast<float>(s.L.cap - 2);
    if (d < 1.f) return 1.f;
    if (d > maxD) return maxD;
    return d;
}

inline void refreshDelay(State& s) {
    // Эффективное время: при sync — доля от глобального темпа (tap), иначе кноб time.
    float effMs = s.timeMs;
    if (s.sync) {
        const float bpm = tempoBpm();
        const float beatMs = 60000.0f / (bpm > 1.0f ? bpm : 120.0f);
        effMs = beatMs * beatDividerFactor(s.div);
    }
    const float want = clampDelay(
        s, effMs * 0.001f * static_cast<float>(s.sampleRate));
    if (std::fabs(want - s.delaySmp) < 0.5f) return;
    s.prevDelaySmp = s.delaySmp;
    s.delaySmp = want;
    s.fadeLen  = std::max(1, static_cast<int>(0.010f * static_cast<float>(s.sampleRate)));
    s.fadeLeft = s.fadeLen;
}

bool init(void* st, int sr) {
    auto& s = *static_cast<State*>(st);
    s.sampleRate = sr > 0 ? sr : 48000;
    const int cap = static_cast<int>(kMaxDelayMs * 0.001f *
                                     static_cast<float>(s.sampleRate)) + 4;
    if (!s.L.alloc(cap)) return false;
    if (!s.R.alloc(cap)) return false;
    s.delaySmp = s.prevDelaySmp = s.timeMs * 0.001f * static_cast<float>(s.sampleRate);
    s.fadeLeft = 0;
    s.dampCoef = 0.f;
    return true;
}

void destroy(void* st) {
    auto& s = *static_cast<State*>(st);
    s.L.release(); s.R.release();
}

void reset(void* st) {
    auto& s = *static_cast<State*>(st);
    if (s.L.buf) std::memset(s.L.buf, 0, sizeof(float) * s.L.cap);
    if (s.R.buf) std::memset(s.R.buf, 0, sizeof(float) * s.R.cap);
    s.L.write = s.R.write = 0;
    s.L.lpState = s.R.lpState = 0.f;
    s.fadeLeft = 0;
}

void set(void* st, const float* v, bool /*bypass*/) {
    auto& s = *static_cast<State*>(st);
    s.timeMs   = std::clamp(v[kTime], 1.f, kMaxDelayMs);
    s.feedback = std::clamp(v[kFeedback], 0.f, 0.95f);
    s.mix      = std::clamp(v[kMix], 0.f, 1.f);
    s.mode     = static_cast<int>(std::clamp(v[kMode], 0.f, 3.f) + 0.5f);
    s.damp     = std::clamp(v[kDamp], 0.f, 1.f);
    s.width    = std::clamp(v[kWidth], 0.f, 1.f);
    s.sync     = (v[kSync] > 0.5f) ? 1 : 0;
    s.div      = static_cast<int>(std::clamp(v[kDiv], 0.f, 4.f) + 0.5f);
    // Демпфирование: коэффициент one-pole в петле (больше damp → сильнее ВЧ-спад).
    s.dampCoef = std::clamp(s.damp * 0.7f, 0.f, 0.95f);
    refreshDelay(s);
}

void process(void* st, float* L, float* R, PFrames frames, const ScParams&) {
    auto& s = *static_cast<State*>(st);
    if (!s.L.buf || !s.R.buf) return;
    refreshDelay(s);

    const int n = static_cast<int>(frames);
    const float d0 = s.delaySmp;
    const float d1 = s.prevDelaySmp;
    const float fb = s.feedback;
    const float mix = s.mix;
    const float damp = s.dampCoef;
    const float widthMix = (1.f - s.width) * 0.5f;
    const int   mode = s.mode;

    // Перекрёстный роутинг по режиму:
    //   stereo:   L→L, R→R
    //   pingpong: L→R, R→L  (и вход суммарно в обе, эхо чередуется)
    //   LR:       crossL→R (правый слушает левый), R→L прямой
    //   RL:       обратное
    int srcL = 0, srcR = 1;   // откуда в L / R берётся задержанный сигнал
    if (mode == 1) { srcL = 1; srcR = 0; }
    else if (mode == 2) { srcL = 1; srcR = 0; }
    else if (mode == 3) { srcL = 0; srcR = 1; }

    int  fadeLeft = s.fadeLeft;
    const int fadeLen = s.fadeLen;

    for (int i = 0; i < n; ++i) {
        // Время с crossfade между старым и новым (без щелчка при смене).
        float zl, zr;
        if (fadeLeft > 0) {
            const float t = static_cast<float>(fadeLen - fadeLeft) / static_cast<float>(fadeLen);
            const float aL = s.L.readF(d1) * (1.f - t) + s.L.readF(d0) * t;
            const float aR = s.R.readF(d1) * (1.f - t) + s.R.readF(d0) * t;
            --fadeLeft;
            zl = aL; zr = aR;
        } else {
            zl = s.L.readF(d0);
            zr = s.R.readF(d0);
        }

        // Выбор источника по режиму (кросс-фид).
        const float outL = (srcL == 0) ? zl : zr;
        const float outR = (srcR == 0) ? zl : zr;

        // Демпфированный сигнал обратной связи (tape-style lowpass).
        s.L.lpState = zl * (1.f - damp) + s.L.lpState * damp;
        s.R.lpState = zr * (1.f - damp) + s.R.lpState * damp;

        // Пишем вход + обратную связь. В ping-pong в петлю заводится
        // ПРОТИВОПОЛОЖНЫЙ канал — это и создаёт «прыжок».
        const float fL = (mode == 1) ? s.R.lpState : s.L.lpState;
        const float fR = (mode == 1) ? s.L.lpState : s.R.lpState;
        s.L.push(L[i] + fL * fb);
        s.R.push(R[i] + fR * fb);

        // Стерео-ширина wet-части.
        const float wl = outL + (outR - outL) * widthMix;
        const float wr = outR + (outL - outR) * widthMix;

        L[i] = L[i] * (1.f - mix) + wl * mix;
        R[i] = R[i] * (1.f - mix) + wr * mix;
    }
    s.fadeLeft = fadeLeft;
}

int latency(const void*) { return 0; }

void processMono(void* st, float* buf, PFrames frames, const ScParams& sc) {
    process(st, buf, buf, frames, sc);
}

const ParamDesc kParams[kNumParams] = {
    { "time",     1.0f, 2000.0f, 300.0f, 0, 1, "ms" },
    { "feedback", 0.0f,    0.95f,  0.3f, 0, 0, "" },
    { "mix",      0.0f,    1.0f,   0.3f, 0, 0, "" },
    { "mode",     0.0f,    3.0f,   0.0f, 1, 0, "" },
    { "damp",     0.0f,    1.0f,   0.0f, 0, 0, "" },
    { "width",    0.0f,    1.0f,   1.0f, 0, 0, "" },
    { "sync",     0.0f,    1.0f,   0.0f, 1, 0, "", "Синхронизация с темпом (tap)" },
    { "div",      0.0f,    4.0f,   2.0f, 1, 0, "", "Делитель: 1/1,1/2,1/4,1/8,1/16" },
};

const KernelDesc kDesc = {
    "delayfx",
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

const KernelDesc& delayFxDesc() { return kDesc; }

} // namespace mixg::dsp
