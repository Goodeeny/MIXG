// Замер EQ8 с включённой динамической полосой (LSP-путь).
#include "dsp/EQ8.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace mixg;
using namespace mixg::dsp;

static double us() {
    using c = std::chrono::steady_clock;
    return std::chrono::duration<double, std::micro>(c::now().time_since_epoch()).count();
}

int main() {
    std::vector<float> st(eq8Desc().state_bytes, 0.0f);
    eq8Desc().init(st.data(), 48000);

    float v[eq8param::kNumParams];
    for (int i = 0; i < eq8param::kNumParams; ++i) v[i] = eq8Desc().params[i].def;
    v[eq8param::kDynBase + 0] = 2000.0f;   // freq
    v[eq8param::kDynBase + 1] = 6.0f;      // gain
    v[eq8param::kDynBase + 2] = 1.0f;      // q
    v[eq8param::kDynBase + 3] = 1.0f;      // enabled
    v[eq8param::kDynBase + 4] = -30.0f;    // threshold
    v[eq8param::kDynBase + 5] = 4.0f;      // ratio
    v[eq8param::kDynBase + 6] = 5.0f;      // attack
    v[eq8param::kDynBase + 7] = 80.0f;     // release
    v[eq8param::kDynBase + 8] = 18.0f;     // range
    eq8Desc().set(st.data(), v, false);

    ScParams sc{};
    std::vector<float> L(64), R(64);
    const int N = 20000;

    const double t0 = us();
    for (int b = 0; b < N; ++b) {
        for (int i = 0; i < 64; ++i) {
            L[i] = 0.4f * std::sin(2.0f * 3.14159265f * 1000.0f * i / 48000.0f);
            R[i] = L[i];
        }
        eq8Desc().process(st.data(), L.data(), R.data(), 64, sc);
    }
    const double t1 = us();
    std::printf("EQ8 (+динамика): %.2f us/block  GR=%.2f dB\n",
                (t1 - t0) / N, eq8Desc().meter(st.data(), 0));
}
