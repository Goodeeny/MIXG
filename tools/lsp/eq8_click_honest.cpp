// Честный замер щелчка: непрерывный поток через движок EQ8, смена gain
// через API-путь (set). Считаем разницу СОСЕДНИХ ВЫХОДНЫХ сэмплов.
//
// Ориентир: 1 кГц, амплитуда 0.3 на 48 кГц -> нормальный перепад ~0.039.
// Щелчок даёт выброс в разы больше.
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
    int atBlk = -1;
    int changes = 0;

    for (int blk = 0; blk < 800; ++blk) {
        // Меняем gain в СЕРЕДИНЕ цикла, как пришло бы от API-потока.
        if (blk % 25 == 12) {
            const float g = ((blk / 25) % 2) ? 9.0f : -9.0f;
            for (int i = 0; i < eq8param::kNumParams; ++i) v[i] = eq8Desc().params[i].def;
            v[3 * 6 + eq8param::kGain] = g;   // полоса 4, 1 кГц
            eq8Desc().set(st.data(), v, false);
            ++changes;
        }

        for (int i = 0; i < N; ++i) {
            L[i] = (float)(0.3 * std::sin(ph));
            ph += 2 * M_PI * 1000.0 / 48000.0;
            R[i] = L[i];
        }
        eq8Desc().process(st.data(), L.data(), R.data(), N, sc);

        for (int i = 0; i < N; ++i) {
            const double d = std::fabs((double)L[i] - (double)prev);
            if (blk > 5 && d > maxDelta) { maxDelta = d; atBlk = blk; }
            prev = L[i];
        }
    }

    std::printf("смен gain: %d | max перепад сэмплов = %.4f (блок %d)\n",
                changes, maxDelta, atBlk);
    std::printf("норма ≈ 0.039 -> %s\n", maxDelta < 0.10 ? "OK" : "ЩЕЛЧОК");
    return maxDelta < 0.10 ? 0 : 1;
}
