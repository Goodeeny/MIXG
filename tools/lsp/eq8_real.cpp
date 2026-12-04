// Сравнение EQ8 (наш) и LSP-пути на ОДИНАКОВОЙ реальной настройке:
// 8 полос с ненулевым gain (как на сцене), не «flat».
#include "dsp/EQ8.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace mixg::dsp;

int main() {
    const int N = 24, FR = 64;

    auto run = [&](const char* tag) {
        std::vector<std::vector<float>> st(N);
        std::vector<std::vector<float>> L(N, std::vector<float>(FR)), R(N, std::vector<float>(FR));
        for (int i = 0; i < N; ++i) {
            st[i].assign((eq8Desc().state_bytes + 3) / 4, 0.f);
            eq8Desc().init(st[i].data(), 48000);
            float v[eq8param::kNumParams];
            for (int p = 0; p < eq8param::kNumParams; ++p) v[p] = eq8Desc().params[p].def;
            for (int b = 0; b < 8; ++b) {
                v[b*6 + 0] = 100.f * (b + 1);
                v[b*6 + 1] = 6.f;       // <-- реальный gain, не flat
                v[b*6 + 2] = 1.f;
                v[b*6 + 3] = 0.f;
                v[b*6 + 4] = 1.f;
                v[b*6 + 5] = 0.f;
            }
            eq8Desc().set(st[i].data(), v, false);
            for (int f = 0; f < FR; ++f) {
                L[i][f] = 0.2f * std::sin(0.13f * (f + i));
                R[i][f] = L[i][f];
            }
        }
        mixg::ScParams sc{};
        using clk = std::chrono::steady_clock;
        for (int w = 0; w < 300; ++w)
            for (int i = 0; i < N; ++i) eq8Desc().process(st[i].data(), L[i].data(), R[i].data(), FR, sc);
        double best = 1e9;
        for (int b = 0; b < 3000; ++b) {
            const auto t0 = clk::now();
            for (int i = 0; i < N; ++i) eq8Desc().process(st[i].data(), L[i].data(), R[i].data(), FR, sc);
            const auto t1 = clk::now();
            best = std::min(best, std::chrono::duration<double, std::micro>(t1 - t0).count());
        }
        std::printf("%-8s : %7.2f us  (%5.2f%% бюджета)\n", tag, best, 100.0 * best / 1333.33);
        for (int i = 0; i < N; ++i) eq8Desc().destroy(st[i].data());
    };

    std::printf("=== EQ8: 24 канала × 8 полос с gain=+6 дБ, блок 64 ===\n");
    run("EQ8");
    return 0;
}
