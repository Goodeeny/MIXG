// Постоянные искажения при gain != 0: спектральный анализ выхода BELL-фильтра.
// Подаём чистый синус 1 кГц, поднимаем полосу 1 кГц на +12 дБ и смотрим:
//  - клиппинг (|x| > 1)
//  - нелинейность (появление гармоник)
//  - нестабильность (рост амплитуды)
#include "dsp/EQ8.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace mixg;
using namespace mixg::dsp;

int main() {
    std::vector<float> st(eq8Desc().state_bytes, 0.0f);
    eq8Desc().init(st.data(), 48000);

    float v[eq8param::kNumParams];
    for (int i = 0; i < eq8param::kNumParams; ++i) v[i] = eq8Desc().params[i].def;
    // Полоса 4 = 1 кГц, boost +12 дБ, Q = 1.
    v[3 * 6 + eq8param::kFreq]    = 1000.0f;
    v[3 * 6 + eq8param::kGain]    = 12.0f;
    v[3 * 6 + eq8param::kQ]       = 1.0f;
    v[3 * 6 + eq8param::kType]    = 0;     // peak
    v[3 * 6 + eq8param::kEnabled] = 1;
    eq8Desc().set(st.data(), v, false);

    const int N = 64;
    std::vector<float> L(N), R(N);
    ScParams sc{};

    // Постоянная фаза между блоками — важно (иначе разрывы на границах).
    double ph = 0.0;
    double peakEarly = 0.0, peakLate = 0.0;
    int clipped = 0;

    for (int blk = 0; blk < 3000; ++blk) {
        for (int i = 0; i < N; ++i) {
            L[i] = (float)(0.3 * std::sin(ph));
            ph += 2 * M_PI * 1000.0 / 48000.0;
            R[i] = L[i];
        }
        eq8Desc().process(st.data(), L.data(), R.data(), N, sc);
        for (int i = 0; i < N; ++i) {
            const double a = std::fabs((double)L[i]);
            if (!std::isfinite(a)) { std::printf("NaN!\n"); return 1; }
            if (a > 1.0) ++clipped;
            if (blk < 300 && a > peakEarly) peakEarly = a;
            if (blk > 2700 && a > peakLate) peakLate = a;
        }
    }

    std::printf("boost +12 dB @1 kHz, вход 0.3:\n");
    std::printf("  пик в начале   = %.4f\n", peakEarly);
    std::printf("  пик в конце    = %.4f  (должно совпадать — иначе нестабильность)\n", peakLate);
    std::printf("  сэмплов >1.0   = %d\n", clipped);
    std::printf("  ожидаемый пик  = %.3f (0.3 * 4'\n", 0.3 * std::pow(10.0, 12.0/20.0));
    return 0;
}
