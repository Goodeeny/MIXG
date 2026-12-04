// Диагностика LSP-пути EQ8: АЧХ на 1 кГц при +6 дБ peak.
// Ожидание: 0.25 * 10^(6/20) = 0.4988.
#include "dsp/EQ8.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace mixg::dsp;

int main() {
    std::vector<float> st(eq8Desc().state_bytes);
    eq8Desc().init(st.data(), 48000);

    float vals[eq8param::kNumParams];
    for (int p = 0; p < eq8param::kNumParams; ++p) vals[p] = eq8Desc().params[p].def;
    vals[0] = 1000.f; vals[1] = 6.f; vals[2] = 1.f;
    vals[3] = eq8param::kTPeak; vals[4] = 1.f;
    for (int b = 1; b < eq8param::kBands; ++b)
        vals[b * eq8param::kStride + eq8param::kEnabled] = 0.f;
    eq8Desc().set(st.data(), vals, false);

    const int n = 48000;
    auto run = [&](const char* tag) {
        std::vector<float> L(n), R(n);
        for (int i = 0; i < n; ++i) {
            L[i] = 0.25f * std::sin(2.f * 3.14159265f * 1000.f * i / 48000.f);
            R[i] = L[i];
        }
        mixg::ScParams sc{};
        eq8Desc().process(st.data(), L.data(), R.data(), n, sc);
        float peak = 0.f;
        for (int i = 40000; i < n; ++i) peak = std::max(peak, std::fabs(L[i]));
        std::printf("%-10s peak %.4f (expect 0.4988)\n", tag, peak);
    };

    run("block1");
    run("block2");
    run("block3");
    return 0;
}
