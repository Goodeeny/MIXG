// АЧХ EQ8: подаём набор синусов, меряем усиление каждого.
// Главная проверка: gain полосы РЕАЛЬНО меняет АЧХ.
#include "dsp/EQ8.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace mixg;
using namespace mixg::dsp;

// Пик на стабильном участке после прогрева (без DFT — без утечек).
static double measureGain(int freq, float gainDb) {
    std::vector<float> st(eq8Desc().state_bytes, 0.0f);
    eq8Desc().init(st.data(), 48000);
    float v[eq8param::kNumParams];
    for (int i = 0; i < eq8param::kNumParams; ++i) v[i] = eq8Desc().params[i].def;
    // Полоса 4 в центр измеряемой частоты.
    v[3 * 6 + eq8param::kFreq] = static_cast<float>(freq);
    v[3 * 6 + eq8param::kGain] = gainDb;
    v[3 * 6 + eq8param::kQ]    = 1.0f;
    eq8Desc().set(st.data(), v, false);

    const int N = 64;
    std::vector<float> L(N), R(N);
    ScParams sc{};
    double ph = 0.0, peak = 0.0;
    const double w = 2 * M_PI * freq / 48000.0;
    for (int blk = 0; blk < 600; ++blk) {
        for (int i = 0; i < N; ++i) {
            L[i] = (float)(0.1 * std::sin(ph));
            ph += w;
            R[i] = L[i];
        }
        eq8Desc().process(st.data(), L.data(), R.data(), N, sc);
        if (blk > 400)
            for (int i = 0; i < N; ++i) peak = std::fmax(peak, std::fabs((double)L[i]));
    }
    return peak / 0.1;   // усиление относительно входа
}

int main() {
    std::printf("%-6s %-8s %-8s %-8s\n", "freq", "0 dB", "+12 dB", "-12 dB");
    int bad = 0;
    for (int f : {100, 1000, 5000}) {
        const double g0  = measureGain(f, 0.0f);
        const double gp  = measureGain(f, 12.0f);
        const double gm  = measureGain(f, -12.0f);
        std::printf("%-6d %-8.4f %-8.4f %-8.4f\n", f, g0, gp, gm);
        if (std::fabs(g0 - 1.0) > 0.02) { std::printf("  !! 0 dB не тождество\n"); ++bad; }
        if (gp < 3.0) { std::printf("  !! +12 dB не даёт усиления (~4x)\n"); ++bad; }
        if (gm > 0.35) { std::printf("  !! -12 dB не даёт ослабления (~0.25x)\n"); ++bad; }
    }
    std::printf("\n%s\n", bad == 0 ? "АЧХ РЕГУЛИРУЕТСЯ" : "АЧХ НЕ РЕГУЛИРУЕТСЯ");
    return bad ? 1 : 0;
}
