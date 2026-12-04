// Быстрый контроль искажений ядра EQ8 по ЦЕЛОЧИСЛЕННЫМ гармоникам.
//
// Метод: на выходе ядра ищем энергию на 2f, 3f, 5f … относительно энергии
// на f (проекции на sin/cos той же гармоники). В отличие от МНК-подгонки
// на нецелом числе периодов, это честно ловит гармонические продукты
// (клиппинг, модуляцию коэффициентов) и не путается с частотной утечкой.
//
// Аргументы: eq8_harm [band] [gain_db] [freq] [lsp]
#include "dsp/EQ8.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace mixg;
using namespace mixg::dsp;

namespace {
const int N = 64;

// Проекция вектора y на sin/cos(t). Возвращает амплитуду этой компоненты.
double harmonicAmp(const std::vector<double>& y, double w, double ph0, int k) {
    double s = 0, c = 0, ss = 0, cc = 0;
    double ph = ph0;
    int i = 0;
    for (double o : y) {
        const double a = std::sin(k * ph), b = std::cos(k * ph);
        s += o * a; c += o * b;
        ss += a * a; cc += b * b;
        ph += w;
        ++i;
    }
    (void)i;
    // Среднеквадратичная норма проекции.
    const double A = 2.0 * s / ss, B = 2.0 * c / cc;
    return std::sqrt(A * A + B * B);
}

std::vector<double> runCapture(void* st, double w, int blocks) {
    double ph = 0.0;
    std::vector<double> out;
    std::vector<float> L(N), R(N);
    ScParams sc{};
    for (int blk = 0; blk < blocks; ++blk) {
        for (int i = 0; i < N; ++i) {
            L[i] = (float)(0.05 * std::sin(ph));
            ph += w;
            R[i] = L[i];
        }
        eq8Desc().process(st, L.data(), R.data(), N, sc);
        if (blk > 700) for (int i = 0; i < N; ++i) out.push_back(L[i]);
    }
    return out;
}
} // namespace

int main(int argc, char** argv) {
    const int   band   = argc > 1 ? std::atoi(argv[1]) : 3;
    const float gainDb = argc > 2 ? (float)std::atof(argv[2]) : 12.0f;
    const double f     = argc > 3 ? std::atof(argv[3]) : 1000.0;
    const int   dyn    = argc > 4 ? std::atoi(argv[4]) : 0;

    std::vector<float> st(eq8Desc().state_bytes, 0.0f);
    eq8Desc().init(st.data(), 48000);
    float v[eq8param::kNumParams];
    for (int i = 0; i < eq8param::kNumParams; ++i) v[i] = eq8Desc().params[i].def;
    v[band * eq8param::kStride + eq8param::kFreq] = (float)f;
    v[band * eq8param::kStride + eq8param::kGain] = gainDb;
    if (dyn) {
        const int b = eq8param::kDynBase;
        v[b + eq8param::kDFreq]    = (float)f;
        v[b + eq8param::kDGain]    = 12.0f;
        v[b + eq8param::kDEnabled] = 1.0f;
        v[b + eq8param::kDThr]     = -30.0f;
        v[b + eq8param::kDRatio]   = 4.0f;
        v[b + eq8param::kDRange]   = 24.0f;
    }
    eq8Desc().set(st.data(), v, false);

    const double w = 2 * M_PI * f / 48000.0;
    auto y = runCapture(st.data(), w, 900);
    const double ph0 = 0.0 - (double)y.size() * w;

    const double a1 = harmonicAmp(y, w, ph0, 1);
    std::printf("полоса %d, gain %+.1f дБ, f=%.0f Гц, dyn=%d\n", band, gainDb, f, dyn);
    std::printf("  H1 (сигнал) : %.6f\n", a1);
    for (int k : {2, 3, 4, 5, 7}) {
        const double ak = harmonicAmp(y, w, ph0, k);
        std::printf("  H%-2d: %9.6f  %+8.1f дБ\n", k, ak,
                    20 * std::log10(ak > 1e-15 ? ak / a1 : 1e-15));
    }
    return 0;
}
