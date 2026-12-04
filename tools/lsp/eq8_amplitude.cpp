// Чистый тест качества фильтра при ненулевом gain.
// Подаём реальный по уровню сигнал и смотрим на НЕЛИНЕЙНОСТЬ:
//  - клиппинг внутри фильтра (|out| больше входа*усиление)
//  - NaN/Inf
//  - дрожание амплитуды (нестабильность коэффициентов)
#include "dsp/EQ8.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace mixg;
using namespace mixg::dsp;

int main() {
    // gain = +12 дБ на 1 кГц, вход 0.7 (громко, как живой сигнал).
    std::vector<float> st(eq8Desc().state_bytes, 0.0f);
    eq8Desc().init(st.data(), 48000);

    float v[eq8param::kNumParams];
    for (int i = 0; i < eq8param::kNumParams; ++i) v[i] = eq8Desc().params[i].def;
    v[3 * 6 + eq8param::kFreq] = 1000.0f;
    v[3 * 6 + eq8param::kGain] = 12.0f;
    v[3 * 6 + eq8param::kQ]    = 1.0f;
    eq8Desc().set(st.data(), v, false);

    const int N = 64;
    std::vector<float> L(N), R(N);
    ScParams sc{};
    double ph = 0.0;

    double maxAbs = 0.0;
    int nan = 0, inf = 0;
    // Следим за стабильностью: пик каждого блока после прогрева.
    double blockPeaks[20]{};
    int bp = 0;

    for (int blk = 0; blk < 1000; ++blk) {
        for (int i = 0; i < N; ++i) {
            L[i] = (float)(0.7 * std::sin(ph));
            ph += 2 * M_PI * 1000.0 / 48000.0;
            R[i] = L[i];
        }
        eq8Desc().process(st.data(), L.data(), R.data(), N, sc);

        double bpk = 0.0;
        for (int i = 0; i < N; ++i) {
            if (std::isnan(L[i]) || std::isnan(R[i])) ++nan;
            else if (std::isinf(L[i]) || std::isinf(R[i])) ++inf;
            else {
                const double a = std::fabs((double)L[i]);
                if (a > maxAbs) maxAbs = a;
                if (a > bpk) bpk = a;
            }
        }
        if (blk > 900 && bp < 20) blockPeaks[bp++] = bpk;
    }

    std::printf("вход 0.7 (+12 дБ на 1 кГц)\n");
    std::printf("  пик выхода   = %.4f  (ожидание 0.7*3.98 = 2.79)\n", maxAbs);
    std::printf("  NaN = %d, Inf = %d\n", nan, inf);

    // Разброс пиков блоков: нестабильность = коэффициенты «гуляют».
    double mn = 1e9, mx = 0.0;
    for (int i = 0; i < bp; ++i) { if (blockPeaks[i] < mn) mn = blockPeaks[i]; if (blockPeaks[i] > mx) mx = blockPeaks[i]; }
    std::printf("  пики блоков: min %.4f max %.4f разброс %.2f%%\n",
                mn, mx, mn > 0 ? (mx - mn) / mn * 100.0 : 0.0);

    if (maxAbs > 1.0) std::printf("  !! ВЫХОД > 1.0 — клип при передаче в float-карту\n");
    if (nan || inf) std::printf("  !! НЕЧИСЛОВЫЕ ЗНАЧЕНИЯ\n");
    if (mn > 0 && (mx - mn) / mn > 0.01) std::printf("  !! НЕСТАБИЛЬНОСТЬ АМПЛИТУДЫ\n");
    return 0;
}
