#include "dsp/EQ8.h"
#include <cmath>
#include <cstdio>
#include <vector>
using namespace mixg;
using namespace mixg::dsp;
int main() {
    std::vector<float> st(eq8Desc().state_bytes, 0.0f);
    eq8Desc().init(st.data(), 48000);
    float v[64];
    for (int i = 0; i < eq8param::kNumParams; ++i) v[i] = eq8Desc().params[i].def;
    v[eq8param::kGain] = 12.0f;
    v[eq8param::kQ]    = 1.0f;
    eq8Desc().set(st.data(), v, false);
    ScParams sc{};
    const int n = 64;
    std::vector<float> L(n), R(n);
    float peakIn = 0, peakOut = 0;
    for (int b = 0; b < 40; ++b) {
        for (int i = 0; i < n; ++i) {
            L[i] = 0.1f * std::sin(2.0f * 3.14159265f * 60.0f * (b * n + i) / 48000.0f);
            R[i] = L[i];
            peakIn = std::fmax(peakIn, std::fabs(L[i]));
        }
        eq8Desc().process(st.data(), L.data(), R.data(), n, sc);
        for (int i = 0; i < n; ++i) peakOut = std::fmax(peakOut, std::fabs(L[i]));
    }
    std::printf("in %.4f out %.4f\n", peakIn, peakOut);
}
