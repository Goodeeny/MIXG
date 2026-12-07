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
#if defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>
#define MIXG_X86 1
#endif

namespace mixg {

// --- SIMD summing (по мотивам Ardour sse_functions_avx_linux.cc) ---
// dst += src * g. AVX (8 float/итер) с откатом на хвост скаляром.
// target("avx") — интринсики доступны без глобального -mavx; выбор
// в рантайме через __builtin_cpu_supports.
#if defined(MIXG_X86)
__attribute__((target("avx")))
inline void mixWithGainAvx(float* dst, const float* src, PFrames n, float g) noexcept {
    const __m256 vg = _mm256_set1_ps(g);
    PFrames i = 0;
    for (; i + 16 <= n; i += 16) {
        __m256 s0 = _mm256_loadu_ps(src + i);
        __m256 s1 = _mm256_loadu_ps(src + i + 8);
        __m256 d0 = _mm256_loadu_ps(dst + i);
        __m256 d1 = _mm256_loadu_ps(dst + i + 8);
        d0 = _mm256_add_ps(d0, _mm256_mul_ps(vg, s0));
        d1 = _mm256_add_ps(d1, _mm256_mul_ps(vg, s1));
        _mm256_storeu_ps(dst + i, d0);
        _mm256_storeu_ps(dst + i + 8, d1);
    }
    for (; i + 8 <= n; i += 8) {
        __m256 d0 = _mm256_add_ps(_mm256_loadu_ps(dst + i),
                                  _mm256_mul_ps(vg, _mm256_loadu_ps(src + i)));
        _mm256_storeu_ps(dst + i, d0);
    }
    for (; i < n; ++i) dst[i] += src[i] * g;
    _mm256_zeroupper();
}

__attribute__((target("avx")))
inline void mixNoGainAvx(float* dst, const float* src, PFrames n) noexcept {
    PFrames i = 0;
    for (; i + 16 <= n; i += 16) {
        __m256 d0 = _mm256_add_ps(_mm256_loadu_ps(dst + i), _mm256_loadu_ps(src + i));
        __m256 d1 = _mm256_add_ps(_mm256_loadu_ps(dst + i + 8), _mm256_loadu_ps(src + i + 8));
        _mm256_storeu_ps(dst + i, d0);
        _mm256_storeu_ps(dst + i + 8, d1);
    }
    for (; i + 8 <= n; i += 8) {
        __m256 d0 = _mm256_add_ps(_mm256_loadu_ps(dst + i), _mm256_loadu_ps(src + i));
        _mm256_storeu_ps(dst + i, d0);
    }
    for (; i < n; ++i) dst[i] += src[i];
    _mm256_zeroupper();
}
#endif

inline void mixWithGainSimd(float* dst, const float* src, PFrames n, float g) noexcept {
#if defined(MIXG_X86)
    if (__builtin_cpu_supports("avx")) { mixWithGainAvx(dst, src, n, g); return; }
#endif
    for (PFrames i = 0; i < n; ++i) dst[i] += src[i] * g;
}

inline void mixNoGainSimd(float* dst, const float* src, PFrames n) noexcept {
#if defined(MIXG_X86)
    if (__builtin_cpu_supports("avx")) { mixNoGainAvx(dst, src, n); return; }
#endif
    for (PFrames i = 0; i < n; ++i) dst[i] += src[i];
}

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

// Защита RT-цепочки от NaN/Inf и «залипающих» денормалов.
// Быстрый путь — чистый скан (без записей); запись только при обнаружении
// проблемы. floor — порог денормала (|x| < floor → 0). Возвращает true,
// если что-то было исправлено (можно логировать/считать счётчик в control).
inline bool sanitizeBlock(float* buf, PFrames n, float floor = 1e-20f) noexcept {
    if (!buf || !n) return false;
    bool fixed = false;
    for (PFrames i = 0; i < n; ++i) {
        const float x = buf[i];
        // std::isfinite(x) == false для NaN и ±Inf.
        if (!std::isfinite(x)) { buf[i] = 0.0f; fixed = true; }
        else if (std::fabs(x) < floor) { buf[i] = 0.0f; }  // денормал → 0
    }
    return fixed;
}

inline void mixWithGain(float* dst, const float* src, PFrames n, float g) noexcept {
    mixWithGainSimd(dst, src, n, g);
}

inline void mixNoGain(float* dst, const float* src, PFrames n) noexcept {
    mixNoGainSimd(dst, src, n);
}

// --- True-peak (inter-sample) оценка: 4× передискретизация ---
// Полифазный 4-фазный FIR (windowed sinc, 8 taps/фаза) — лёгкий, точнее
// sample-peak на ~0.5 дБ. Возвращает максимум |inter-sample| по блоку.
// state — история 8 предыдущих сэмплов (обновляется).
namespace detail_tp {
// Коэффициенты 4 фаз × 8 taps (нормированные, окно Ханна).
static const float kTpCoef[4][8] = {
    { 0.000000f, -0.027651f,  0.000000f,  0.311912f,  0.715739f,  0.027651f, -0.055502f,  0.027651f },
    {-0.018507f,  0.000000f,  0.182941f,  0.635979f,  0.235956f, -0.054178f,  0.036987f, -0.018778f },
    { 0.027651f, -0.055502f,  0.027651f,  0.715739f,  0.311912f,  0.000000f, -0.027651f,  0.000000f },
    {-0.018778f,  0.036987f, -0.054178f,  0.235956f,  0.635979f,  0.182941f,  0.000000f, -0.018507f },
};
} // namespace detail_tp

inline float truePeakBlock(const float* buf, PFrames n, float (&hist)[8]) noexcept {
    float peak = 0.0f;
    for (PFrames i = 0; i < n; ++i) {
        // сдвиг истории
        for (int k = 7; k > 0; --k) hist[k] = hist[k - 1];
        hist[0] = buf[i];
        const float a = std::fabs(buf[i]);
        if (a > peak) peak = a;
        // 4 inter-sample фазы
        for (int ph = 0; ph < 4; ++ph) {
            float v = 0.0f;
            const float* c = detail_tp::kTpCoef[ph];
            for (int k = 0; k < 8; ++k) v += c[k] * hist[k];
            v = std::fabs(v);
            if (v > peak) peak = v;
        }
    }
    return peak;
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

// --- LUFS / BS.1770: K-weighting (2 biquad) + блочная мощность ---
// Коэффициенты K-weighting стадии 1 (high-shelf) и 2 (high-pass) для 48 kHz.
// Для других FS коэффициенты пересчитываются; у нас 48k — фиксируем.
struct KWeight {
    // Стадия 1: high shelf (+4 dB @ ~1500 Гц)
    float s1b0 = 1.53512485958697f, s1b1 = -2.69169618940638f, s1b2 = 1.19839281085285f;
    float s1a1 = -1.69065929318241f, s1a2 = 0.73248077421585f;
    // Стадия 2: high-pass (~38 Гц)
    float s2b0 = 1.0f, s2b1 = -2.0f, s2b2 = 1.0f;
    float s2a1 = -1.99004745483398f, s2a2 = 0.99007225036621f;
    float x1 = 0, x2 = 0, y1 = 0, y2 = 0;   // стадия 1 состояние
    float u1 = 0, u2 = 0, v1 = 0, v2 = 0;   // стадия 2 состояние

    float process(float x) noexcept {
        // стадия 1
        float y = s1b0 * x + s1b1 * x1 + s1b2 * x2 - s1a1 * y1 - s1a2 * y2;
        x2 = x1; x1 = x; y2 = y1; y1 = y;
        // стадия 2
        float v = s2b0 * y + s2b1 * u1 + s2b2 * u2 - s2a1 * v1 - s2a2 * v2;
        u2 = u1; u1 = y; v2 = v1; v1 = v;
        return v;
    }
    void reset() noexcept { x1 = x2 = y1 = y2 = u1 = u2 = v1 = v2 = 0; }
};

} // namespace mixg
