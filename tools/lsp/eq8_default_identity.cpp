// EQ8 по умолчанию: только band1 (68 Гц, gain=0) включена, остальные выкл.
// Но LSP-путь включает ВСЕ 8 полос. Проверяем, тождественно ли это.
#include "dsp/LspDsp.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace mixg::dsp::lsp;

int main() {
    if (!available()) return 0;
    Peq8 eq;
    eq.init(48000);

    // Как в живом состоянии: band1 активна с gain 0, остальные gain 0 ВЫКЛ.
    const float freqs[8] = { 68, 6199, 478, 1000, 2500, 5000, 8000, 12000 };
    // LSP-путь: выключенная полоса должна стать FLT_NONE (-1)
    eq.setBand(0, 0, freqs[0], 0.0f, 0.70f);
    for (int b = 1; b < 8; ++b) eq.setBand(b, -1, freqs[b], 0.0f, 0.70f);

    const int N = 64;
    std::vector<float> L(N), R(N), L0(N);
    double maxErr = 0.0;
    for (int blk = 0; blk < 300; ++blk) {
        for (int i = 0; i < N; ++i) {
            const double t = (blk * N + i) / 48000.0;
            // Музыкальный по уровню сигнал: 100 Гц + 1 кГц + 5 кГц.
            L0[i] = (float)(0.3 * std::sin(2 * M_PI * 100.0 * t) +
                            0.3 * std::sin(2 * M_PI * 1000.0 * t) +
                            0.2 * std::sin(2 * M_PI * 5000.0 * t));
        }
        for (int i = 0; i < N; ++i) { L[i] = L0[i]; R[i] = L0[i]; }
        eq.process(L.data(), R.data(), N);
        if (blk > 50)
            for (int i = 0; i < N; ++i) {
                const double e = std::fabs((double)L[i] - (double)L0[i]);
                if (e > maxErr) maxErr = e;
            }
    }
    std::printf("EQ8 default (band1 gain=0, rest off): maxErr = %.3e  %s\n",
                maxErr, maxErr < 1e-4 ? "ТОЖДЕСТВО" : "=> КРАСИТ ЗВУК");
    return 0;
}
