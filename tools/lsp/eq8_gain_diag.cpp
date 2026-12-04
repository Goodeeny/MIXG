// Где именно разрыв: непрерывный поток через смену gain, без пересоздания.
// Смотрим производную сигнала (разницу соседних сэмплов) — щелчок виден
// как резкий выброс.
#include "dsp/EQ8.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace mixg;
using namespace mixg::dsp;

int main() {
    std::vector<float> st(eq8Desc().state_bytes, 0.0f);
    eq8Desc().init(st.data(), 48000);

    float v[eq8param::kNumParams];
    for (int i = 0; i < eq8param::kNumParams; ++i) v[i] = eq8Desc().params[i].def;
    eq8Desc().set(st.data(), v, false);

    const int N = 64;
    std::vector<float> L(N), R(N);
    ScParams sc{};
    double ph = 0.0;
    float prev = 0.0f;
    double maxDelta = 0.0;
    int maxDeltaBlk = -1, maxDeltaIdx = -1;

    // Держим непрерывную фазу; gain меняем на границе блока (как API).
    for (int blk = 0; blk < 400; ++blk) {
        if (blk % 20 == 10) {
            const float g = ((blk / 20) % 2) ? 6.0f : -6.0f;
            for (int i = 0; i < eq8param::kNumParams; ++i) v[i] = eq8Desc().params[i].def;
            v[3 * 6 + eq8param::kGain] = g;
            eq8Desc().set(st.data(), v, false);
        }
        for (int i = 0; i < N; ++i) {
            L[i] = (float)(0.3 * std::sin(ph));
            ph += 2 * M_PI * 1000.0 / 48000.0;
            R[i] = L[i];
        }
        eq8Desc().process(st.data(), L.data(), R.data(), N, sc);

        for (int i = 0; i < N; ++i) {
            const double d = std::fabs((double)L[i] - (double)prev);
            if (blk > 5 && d > maxDelta) { maxDelta = d; maxDeltaBlk = blk; maxDeltaIdx = i; }
            prev = L[i];
        }
    }

    // Для сравнения: обычный перепад 1 кГц синуса 0.3 на 48 кГц ≈ 0.039.
    std::printf("max sample-to-sample delta = %.4f (блок %d, сэмпл %d)\n",
                maxDelta, maxDeltaBlk, maxDeltaIdx);
    std::printf("норма для 1 кГц/0.3 ≈ 0.039 -> %s\n",
                maxDelta < 0.15 ? "OK" : "СКАЧОК (щелчок)");
    return 0;
}
