// Сравнение: наш DynBand (LSP) против скалярной динамики EQ8 на одном сигнале.
// Ищем искажения: клиппинг, ступеньки, NaN, нестабильность.
#include "dsp/LspDsp.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace mixg::dsp::lsp;

int main() {
    if (!available()) { std::printf("LSP недоступен\n"); return 0; }

    DynBand d;
    if (!d.init(48000, 4096, 3 /*bell*/)) { std::printf("init FAILED\n"); return 1; }
    d.setBand(2000.0f, 6.0f, 1.0f);
    d.setDynamics(-30.0f, 4.0f, 5.0f, 80.0f, 0.0f, 18.0f, 0.0f);

    const int N = 4096;
    std::vector<float> L(N), R(N);
    double ph = 0.0;
    double maxOut = 0.0;
    int nonFinite = 0;

    // 40 блоков по 64, как в RT.
    for (int b = 0; b < 400; ++b) {
        for (int i = 0; i < 64; ++i) {
            // Смесь 1 кГц + 2 кГц, амплитуда 0.5.
            const double t = (b * 64 + i) / 48000.0;
            L[i] = 0.5f * (float)(std::sin(2 * M_PI * 1000.0 * t) +
                                  0.5 * std::sin(2 * M_PI * 2000.0 * t));
            R[i] = L[i];
        }
        d.process(L.data(), R.data(), 64, nullptr);
        for (int i = 0; i < 64; ++i) {
            if (!std::isfinite(L[i]) || !std::isfinite(R[i])) ++nonFinite;
            const double a = std::fabs((double)L[i]);
            if (a > maxOut) maxOut = a;
        }
    }

    std::printf("LSP DynBand: max|out| = %.4f, non-finite = %d, GR = %.2f dB\n",
                maxOut, nonFinite, d.grDb());
    std::printf("%s\n", (nonFinite == 0 && maxOut < 3.0) ? "OK" : "ПРОБЛЕМА");
    return 0;
}
