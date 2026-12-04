// Скрип при движении GAIN: идём через РЕАЛЬНЫЙ путь EQ8 (set + process),
// как это делает движок, и измеряем разрыв на границе блока.
//
// До фикса LSP перестраивал каскады внутри process() → разрыв ~0.75.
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
    std::vector<float> L(N), R(N), prev(N);
    ScParams sc{};
    double maxJump = 0.0;
    int changes = 0;
    double ph = 0.0;

    for (int blk = 0; blk < 600; ++blk) {
        for (int i = 0; i < N; ++i) {
            L[i] = (float)(0.3 * std::sin(ph));
            ph += 2 * M_PI * 1000.0 / 48000.0;
            R[i] = L[i];
        }
        // Каждые 20 блоков двигаем gain полосы 4 (1 кГц) — как ручкой.
        if (blk % 20 == 0 && blk > 0) {
            const float g = ((blk / 20) % 2) ? 6.0f : -6.0f;
            for (int i = 0; i < eq8param::kNumParams; ++i) v[i] = eq8Desc().params[i].def;
            v[3 * 6 + eq8param::kGain] = g;      // band4 gain
            eq8Desc().set(st.data(), v, false);
            ++changes;
        }
        prev = L;
        eq8Desc().process(st.data(), L.data(), R.data(), N, sc);

        if (blk > 10) {
            const double j = std::fabs((double)L[0] - (double)prev[N - 1]);
            if (j > maxJump) maxJump = j;
        }
    }

    std::printf("EQ8 gain changes: %d, max jump = %.4f  %s\n",
                changes, maxJump,
                maxJump < 0.30 ? "OK (без щелчка)" : "=> ЩЕЛЧОК");
    return maxJump < 0.30 ? 0 : 1;
}
