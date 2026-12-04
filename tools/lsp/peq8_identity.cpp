// Проверка: 8 полос LSP Peq8 при gain = 0 должны быть ТОЖДЕСТВОМ.
// Если это не так — EQ8 «красит» звук просто от добавления в слот.
#include "dsp/LspDsp.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace mixg::dsp::lsp;

int main() {
    if (!available()) { std::printf("LSP нет\n"); return 0; }

    Peq8 eq;
    if (!eq.init(48000)) { std::printf("init FAILED\n"); return 1; }

    // Ровно дефолты EQ8: 8 полос, gain = 0, разные частоты, Q=0.7, peak.
    const float freqs[8] = { 60, 150, 400, 1000, 2500, 5000, 8000, 12000 };
    for (int b = 0; b < 8; ++b) eq.setBand(b, 0 /*BELL*/, freqs[b], 0.0f, 0.7f);

    const int N = 64;
    std::vector<float> L(N), R(N), L0(N), R0(N);
    double ph = 0.0;
    double maxErr = 0.0;

    for (int blk = 0; blk < 200; ++blk) {
        for (int i = 0; i < N; ++i) {
            const double t = (blk * N + i) / 48000.0;
            L0[i] = (float)(0.5 * std::sin(2 * M_PI * 1000.0 * t));
            R0[i] = L0[i];
        }
        L = L0; R = R0;
        eq.process(L.data(), R.data(), N);

        // Пропускаем первые блоки — фильтр разгоняется.
        if (blk > 20) {
            for (int i = 0; i < N; ++i) {
                const double e = std::fabs((double)L[i] - (double)L0[i]);
                if (e > maxErr) maxErr = e;
            }
        }
    }

    std::printf("Peq8 @ gain=0: maxErr = %.3e  %s\n", maxErr,
                maxErr < 1e-4 ? "ТОЖДЕСТВО" : "=> EQ КРАСИТ ЗВУК!");
    return maxErr < 1e-4 ? 0 : 1;
}
