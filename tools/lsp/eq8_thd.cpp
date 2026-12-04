// Ищем НЕЛИНЕЙНОСТЬ фильтра при малом уровне (клип исключён).
// Подаём синус 0.05 (−26 дБ), boost +6 дБ -> пик ~0.1, клипа нет.
// Если на выходе есть гармоники 2f/3f — фильтр нелинеен (баг), это скрип.
#include "dsp/EQ8.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace mixg;
using namespace mixg::dsp;

// DFT одной частоты по окну (без оконной функции — достаточно для отношения).
static double magAt(const std::vector<double>& x, double freq, double sr, int start) {
    const int n = static_cast<int>(x.size()) - start;
    double re = 0.0, im = 0.0;
    for (int i = 0; i < n; ++i) {
        const double a = 2 * M_PI * freq * i / sr;
        re += x[start + i] * std::cos(a);
        im -= x[start + i] * std::sin(a);
    }
    return std::sqrt(re * re + im * im) / n;
}

int main() {
    std::vector<float> st(eq8Desc().state_bytes, 0.0f);
    eq8Desc().init(st.data(), 48000);
    float v[eq8param::kNumParams];
    for (int i = 0; i < eq8param::kNumParams; ++i) v[i] = eq8Desc().params[i].def;
    v[3 * 6 + eq8param::kFreq] = 1000.0f;
    v[3 * 6 + eq8param::kGain] = 6.0f;
    v[3 * 6 + eq8param::kQ]    = 1.0f;
    eq8Desc().set(st.data(), v, false);

    const int N = 64;
    std::vector<float> L(N), R(N);
    ScParams sc{};
    std::vector<double> out;
    double ph = 0.0;

    for (int blk = 0; blk < 800; ++blk) {
        for (int i = 0; i < N; ++i) {
            L[i] = (float)(0.05 * std::sin(ph));
            ph += 2 * M_PI * 1000.0 / 48000.0;
            R[i] = L[i];
        }
        eq8Desc().process(st.data(), L.data(), R.data(), N, sc);
        if (blk > 600) for (int i = 0; i < N; ++i) out.push_back(L[i]);
    }

    double pk = 0.0;
    for (double v : out) pk = std::fmax(pk, std::fabs(v));
    std::printf("пик выхода = %.6f (вход 0.05)\n", pk);

    const double f = 1000.0, sr = 48000.0;
    const double m1 = magAt(out, f, sr, 0);
    const double m2 = magAt(out, 2 * f, sr, 0);
    const double m3 = magAt(out, 3 * f, sr, 0);

    std::printf("выход: 1k = %.6f, 2k = %.6f, 3k = %.6f\n", m1, m2, m3);
    const double thd = (m2 + m3) / (m1 > 1e-12 ? m1 : 1.0);
    std::printf("THD (2k+3k)/1k = %.6f  (%.1f dB)\n", thd,
                20 * std::log10(thd > 1e-12 ? thd : 1e-12));
    std::printf("%s\n", thd < 1e-3 ? "ЛИНЕЕН (искажений нет)" : "НЕЛИНЕЕН => скрип");
    return 0;
}
