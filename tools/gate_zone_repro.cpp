// MIX.G — репро: гейт с дефолтными zone=0, hyst=0.
// Ожидание: громкий сигнал открывает, тихий — закрывает на range.
// Факт (см. вывод): после открытия гейт остаётся открытым навсегда.
#include "dsp/Gate.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace mixg;
using namespace mixg::dsp;

int main() {
    std::vector<float> st;
    st.assign(gateDesc().state_bytes, 0.0f);
    gateDesc().init(st.data(), 48000);
    float v[gateparam::kNumParams] = {-20.f /*thr*/, 60.f /*range*/, 1.f /*atk*/,
                                      20.f /*rel*/, 0.f /*hold*/, 0.f /*zone*/, 0.f /*hyst*/};
    gateDesc().set(st.data(), v, false);
    ScParams sc{};

    const int n = 512;
    std::vector<float> L(n), R(n);
    // 20 блоков громко (~-6 дБ), затем 40 блоков тихо (~-60 дБ).
    for (int b = 0; b < 60; ++b) {
        const float amp = b < 20 ? 0.5f : 0.001f;
        for (int i = 0; i < n; ++i) { L[i] = amp * std::sin(0.2f * i); R[i] = L[i]; }
        gateDesc().process(st.data(), L.data(), R.data(), n, sc);
        const float gr = gateDesc().meter(st.data(), gateparam::kMeterGr);
        const float open = gateDesc().meter(st.data(), gateparam::kMeterOpen);
        const float env = gateDesc().meter(st.data(), gateparam::kMeterEnv);
        if (b < 3 || b == 19 || b % 10 == 0 || b == 59)
            std::printf("block %2d amp %6.3f  env %7.1f dB  open %.0f  GR %7.1f dB\n",
                        b, amp, env, open, gr);
    }
    const float gr = gateDesc().meter(st.data(), gateparam::kMeterGr);
    std::printf("\nRESULT: %s\n", gr < -40.f ? "OK — гейт закрылся"
                                             : "BUG — гейт не закрылся");
    return gr < -40.f ? 0 : 1;
}
