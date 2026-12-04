// MIX.G — утилиты обработки float-буферов и скалярной математики.
// RT-safe: только указатели и целые, никаких аллокаций.
#pragma once

#include "core/Types.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#if defined(__SSE__)
#include <xmmintrin.h>
#endif

namespace mixg {

// --- dB <-> линейная амплитуда ---
inline float dbToLin(float db) noexcept {
    return db <= kSilenceDb ? 0.0f : std::pow(10.0f, db * 0.05f);
}

inline float linToDb(float lin) noexcept {
    return lin <= kLogFloorLin ? kLogFloorDb : 20.0f * std::log10(lin);
}

// --- Буферы ---
inline void zero(float* buf, PFrames n) noexcept {
    if (buf && n) std::memset(buf, 0, sizeof(float) * n);
}

inline float peakOf(const float* buf, PFrames n) noexcept {
    float p = 0.0f;
    for (PFrames i = 0; i < n; ++i) {
        const float a = std::fabs(buf[i]);
        if (a > p) p = a;
    }
    return p;
}

inline void mixWithGain(float* dst, const float* src, PFrames n, float g) noexcept {
    for (PFrames i = 0; i < n; ++i) dst[i] += src[i] * g;
}

inline void mixNoGain(float* dst, const float* src, PFrames n) noexcept {
    for (PFrames i = 0; i < n; ++i) dst[i] += src[i];
}

// Плавный gain от g0 к g1 за n сэмплов. Возвращает конечное значение.
inline float rampGain(float* buf, PFrames n, float g0, float g1) noexcept {
    if (n == 0) return g1;
    if (g0 == g1) {
        if (g1 != 1.0f) for (PFrames i = 0; i < n; ++i) buf[i] *= g1;
        return g1;
    }
    const float step = (g1 - g0) / static_cast<float>(n);
    float g = g0;
    for (PFrames i = 0; i < n; ++i) {
        g += step;
        buf[i] *= g;
    }
    return g1;
}

// Кольцевой буфер задержки (моно).
// Индексы двигаются инкрементом (без %) — блоки короче размера кольца.
struct DelayLine {
    float* buf = nullptr;
    int    size = 0;
    int    write = 0;
    int    delay = 0;   // задержка в сэмплах

    bool valid() const noexcept { return buf && size > 0; }

    void clear() noexcept {
        if (buf) std::memset(buf, 0, sizeof(float) * static_cast<size_t>(size));
        write = 0;
    }

    // Прогон блока через кольцо; задержка берётся из поля delay.
    void process(const float* in, float* out, PFrames n) noexcept {
        if (!valid() || delay <= 0) {
            if (in != out) std::memcpy(out, in, sizeof(float) * n);
            return;
        }
        const int d = (delay >= size) ? size - 1 : delay;
        int wr = write;
        int rd = wr - d;
        if (rd < 0) rd += size;
        for (PFrames i = 0; i < n; ++i) {
            buf[wr] = in[i];
            out[i] = buf[rd];
            if (++wr >= size) wr = 0;
            if (++rd >= size) rd = 0;
        }
        write = wr;
    }
};

// --- FPU: FTZ + DAZ на потоке (вызывать один раз до RT-цикла) ---
inline void setupFpu() noexcept {
#if defined(__SSE__)
    _mm_setcsr(_mm_getcsr() | 0x8040);
#endif
}

} // namespace mixg
