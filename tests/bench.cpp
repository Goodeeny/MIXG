// MIX.G — бенчмарк: проверка бюджета блока при заданной конфигурации.
// Запуск: ./mixg_bench [strips] [slotsPerStrip] [period]
#include "plan/Model.h"
#include "plan/Plan.h"
#include "plan/PlanCompiler.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>

int main(int argc, char** argv) {
    const int  nStrips = argc > 1 ? std::atoi(argv[1]) : 16;
    const int  nSlots  = argc > 2 ? std::atoi(argv[2]) : 2;
    const int  period  = argc > 3 ? std::atoi(argv[3]) : 64;

    mixg::EngineModel m;
    m.sampleRate = 48000;
    m.period     = period;
    m.stripCount.store(nStrips);
    m.outCount.store(2);

    for (int i = 0; i < nStrips; ++i) {
        auto& s = m.strips[i];
        s.active.store(1);
        s.physInput.store(i < 2 ? i : 0);
        s.faderDb.value.store(-6.0f);
        s.slotCount.store(static_cast<uint8_t>(nSlots));
        for (int k = 0; k < nSlots; ++k) {
            switch (k % 3) {
                case 0: s.slots[k].type = "eq8";  break;
                case 1: s.slots[k].type = "gate"; break;
                default: s.slots[k].type = "comp"; break;
            }
        }
    }
    m.outs[0].physOutput.store(0);
    m.outs[0].enabled[0].store(1);
    m.outs[1].physOutput.store(1);
    m.outs[1].enabled[1].store(1);

    mixg::PlanCompiler c;
    std::string err;
    auto plan = c.compile(m, nullptr, &err);
    if (!plan) { std::fprintf(stderr, "compile failed: %s\n", err.c_str()); return 1; }

    float* in[2] = { new float[period](), new float[period]() };
    float* out[2] = { new float[period](), new float[period]() };
    in[0][0] = 0.1f; in[1][0] = -0.1f;

    const int blocks = 20000;
    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < blocks; ++i) plan->run(in, 2, out, 2, period);
    auto t1 = std::chrono::steady_clock::now();

    const double us = std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count();
    const double perBlock = us / blocks;
    const double budget = 1.0e6 * period / 48000.0;
    std::printf("MIX.G bench: %d strips, %d slots, period %d, 48 kHz\n", nStrips, nSlots, period);
    std::printf("  per block: %.2f us   budget: %.2f us   load: %.1f%%\n",
                perBlock, budget, 100.0 * perBlock / budget);

    delete[] in[0]; delete[] in[1];
    delete[] out[0]; delete[] out[1];
    return 0;
}
