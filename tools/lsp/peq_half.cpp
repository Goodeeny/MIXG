#include "dsp/LspDsp.h"
#include <cmath>
#include <cstdio>
#include <vector>
using namespace mixg::dsp::lsp;

int main() {
    Peq8 eq;
    eq.init(48000);
    const float freqs[8] = {60,150,400,1000,2500,5000,8000,12000};
    for (int b = 0; b < 8; ++b) eq.setBand(b, 0, freqs[b], 0.0f, 0.7f);
    eq.applyPending();

    const int N = 64;
    std::vector<float> L(N), R(N);
    double ph = 0.0, peakL = 0, peakR = 0;
    for (int blk = 0; blk < 400; ++blk) {
        for (int i = 0; i < N; ++i) {
            L[i] = (float)(0.05*std::sin(ph)); ph += 2*M_PI*1000.0/48000.0;
            R[i] = L[i];
        }
        eq.process(L.data(), R.data(), N);
        if (blk > 200) for (int i = 0; i < N; ++i) {
            peakL = std::fmax(peakL, std::fabs((double)L[i]));
            peakR = std::fmax(peakR, std::fabs((double)R[i]));
        }
    }
    std::printf("Peq8: вход 0.05 -> L %.6f  R %.6f\n", peakL, peakR);
    std::printf("fading=%d\n", (int)eq.fading());
}
