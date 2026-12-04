// Что реально происходит внутри DynBand на 60 Гц.
#include "dsp/LspDsp.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace mixg::dsp::lsp;

int main() {
    if (!available()) return 0;
    const int N = 64;
    const double w = 2 * M_PI * 60.0 / 48000.0;

    DynBand d;
    d.init(48000, 4096, 3);
    d.setBand(1000.0f, 6.0f, 1.0f);
    d.setDynamics(0.0f, 4.0f, 5.0f, 100.0f, 0.0f, 18.0f, 0.0f);  // порог 0 dB — не срабатывает

    std::vector<float> L(N), R(N), L0(N);
    double ph = 0.0;
    for (int b = 0; b < 2000; ++b) {
        for (int i = 0; i < N; ++i) {
            L[i] = (float)(0.3 * std::sin(ph)); ph += w;
            R[i] = L[i];
            L0[i] = L[i];
        }
        d.process(L.data(), R.data(), N, nullptr);
        if (b == 1600 || b == 1999) {
            double pin = 0, pout = 0;
            for (int i = 0; i < N; ++i) {
                pin = std::fmax(pin, std::fabs((double)L0[i]));
                pout = std::fmax(pout, std::fabs((double)L[i]));
            }
            std::printf("блок %d: вход %.4f выход %.4f (x%.3f) GR %.2f dB\n",
                        b, pin, pout, pout / pin, d.grDb());
        }
    }
    return 0;
}
