// Динамическая полоса: та же ошибка со стерео, что была у Peq8?
// Проверяем нелинейность DynBand. Если ~-33 дБ — состояние L/R смешано.
#include "dsp/LspDsp.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace mixg::dsp::lsp;

static void report(const char* name, std::vector<double>& out, double w, double start) {
    double ph = start;
    double ss=0, cc=0, sc2=0, so=0, co=0;
    for (double o : out) {
        const double s = std::sin(ph), c = std::cos(ph);
        ss += s*s; cc += c*c; sc2 += s*c; so += o*s; co += o*c; ph += w;
    }
    const double det = ss*cc - sc2*sc2;
    const double A = (so*cc - co*sc2)/det, B = (co*ss - so*sc2)/det;
    ph = start;
    double err2=0, sig2=0;
    for (double o : out) {
        const double m = A*std::sin(ph) + B*std::cos(ph);
        err2 += (o-m)*(o-m); sig2 += m*m; ph += w;
    }
    std::printf("%-22s амплитуда %.5f нелинейность %.1f dB\n", name,
                std::sqrt(A*A+B*B),
                10*std::log10(err2>0 ? err2/(sig2>0?sig2:1) : 1e-30));
}

int main() {
    if (!available()) return 0;
    const int N = 64;
    const double w = 2 * M_PI * 1000.0 / 48000.0;

    // 1) Динамика ВЫКЛЮЧЕНА, только статический gain полосы +6 дБ.
    {
        DynBand d;
        d.init(48000, N, 3 /*bell*/);
        d.setBand(1000.0f, 6.0f, 1.0f);
        d.setDynamics(0.0f, 4.0f, 5.0f, 100.0f, 0.0f, 18.0f, 0.0f);  // порог выше сигнала: компрессор не работает

        std::vector<float> L(N), R(N);
        std::vector<double> out;
        double ph = 0.0;
        for (int b = 0; b < 900; ++b) {
            for (int i = 0; i < N; ++i) {
                L[i] = (float)(0.05*std::sin(ph)); ph += w; R[i] = L[i];
            }
            d.process(L.data(), R.data(), N, nullptr);
            if (b > 700) for (int i = 0; i < N; ++i) out.push_back(L[i]);
        }
        report("dyn static +6dB", out, w, ph - (double)out.size()*w);
    }

    // 2) Низкая частота 60 Гц — вы говорите, там «странно».
    {
        const double w60 = 2 * M_PI * 60.0 / 48000.0;
        DynBand d;
        d.init(48000, N, 3);
        d.setBand(60.0f, 6.0f, 1.0f);
        d.setDynamics(0.0f, 4.0f, 5.0f, 100.0f, 0.0f, 18.0f, 0.0f);  // порог выше сигнала: компрессор не работает

        std::vector<float> L(N), R(N);
        std::vector<double> out;
        double ph = 0.0;
        for (int b = 0; b < 2000; ++b) {
            for (int i = 0; i < N; ++i) {
                L[i] = (float)(0.3*std::sin(ph)); ph += w60; R[i] = L[i];
            }
            d.process(L.data(), R.data(), N, nullptr);
            if (b > 1600) for (int i = 0; i < N; ++i) out.push_back(L[i]);
        }
        report("dyn 60Hz +6dB", out, w60, ph - (double)out.size()*w60);
    }
    return 0;
}
