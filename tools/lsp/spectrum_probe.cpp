#include "core/Spectrum.h"
#include <cmath>
#include <cstdio>
#include <vector>
using namespace mixg;
int main() {
    SpectrumAnalyzer sa;
    std::printf("init=%d ready=%d\n", (int)sa.init(48000, 2048), (int)sa.ready());
    const int sr = 48000; double ph = 0.0;
    std::vector<float> b(64);
    // Подаём блоками, update() после каждого — как control-loop.
    for (int k = 0; k < 400; ++k) {
        for (int i = 0; i < 64; ++i) { b[i] = 0.5f * (float)std::sin(ph); ph += 2 * M_PI * 1000.0 / sr; }
        sa.pushBlock(b.data(), 64);
        if (k % 3 == 0) sa.update();
    }
    sa.update();
    float bins[128]; int n = sa.read(bins, 128);
    int pk = 0; for (int i = 1; i < n; ++i) if (bins[i] > bins[pk]) pk = i;
    const float lo = sa.freqLow(), hi = sa.freqHigh();
    float f = lo * std::pow(hi / lo, (float)pk / (n - 1));
    std::printf("n=%d peak bin=%d f=%.0f val=%.2f\n", n, pk, f, bins[pk]);
}
