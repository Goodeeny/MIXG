// Peq8 (мой мост) против LSP напрямую. Оба: BELL, 1 кГц, +12 дБ, Q=1.
// Разница покажет, портит ли мой мост.
#include "dsp/LspDsp.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace mixg::dsp::lsp;

static void measure(const char* name, std::vector<double>& out, double w, double startPhase) {
    double ph = startPhase;
    double ss = 0, cc = 0, sc2 = 0, so = 0, co = 0;
    for (double o : out) {
        const double s = std::sin(ph), c = std::cos(ph);
        ss += s * s; cc += c * c; sc2 += s * c; so += o * s; co += o * c;
        ph += w;
    }
    const double det = ss * cc - sc2 * sc2;
    const double A = (so * cc - co * sc2) / det;
    const double B = (co * ss - so * sc2) / det;
    ph = startPhase;
    double err2 = 0, sig2 = 0;
    for (double o : out) {
        const double m = A * std::sin(ph) + B * std::cos(ph);
        err2 += (o - m) * (o - m); sig2 += m * m;
        ph += w;
    }
    std::printf("%-10s амплитуда %.5f (x%.3f) нелинейность %.1f dB\n", name,
                std::sqrt(A * A + B * B), std::sqrt(A * A + B * B) / 0.05,
                10 * std::log10(err2 > 0 ? err2 / (sig2 > 0 ? sig2 : 1) : 1e-30));
}

int main() {
    if (!available()) return 0;
    const int N = 64;
    const double w = 2 * M_PI * 1000.0 / 48000.0;

    Peq8 eq;
    eq.init(48000);
    const float freqs[8] = {60,150,400,1000,2500,5000,8000,12000};
    for (int b = 0; b < 8; ++b) {
        // Только полоса 4 (индекс 3) с +12, остальные 0.
        eq.setBand(b, b == 3 ? 0 : -1, freqs[b], b == 3 ? 12.0f : 0.0f, 1.0f);
    }
    eq.applyPending();

    std::vector<float> L(N), R(N);
    std::vector<double> out;
    double ph = 0.0;
    for (int blk = 0; blk < 900; ++blk) {
        for (int i = 0; i < N; ++i) {
            L[i] = (float)(0.05 * std::sin(ph)); ph += w; R[i] = L[i];
        }
        eq.process(L.data(), R.data(), N);
        if (blk > 700) for (int i = 0; i < N; ++i) out.push_back(L[i]);
    }
    measure("Peq8", out, w, ph - (double)out.size() * w);
    return 0;
}
