// MIX.G — бенчмарк: бюджет блока при реалистичной живой раскладке.
//
// Запуск: ./mixg_bench [strips] [slotsPerStrip] [period] [--groups=4 --aux=2 --fx=2]
//
// Считаем то, что реально происходит на сцене: много каналов с обработкой,
// сабгруппы, мониторные AUX с посылами и FX-возвраты. Главная цифра —
// нагрузка на RT-поток относительно бюджета блока.
#include "plan/Model.h"
#include "plan/Plan.h"
#include "plan/PlanCompiler.h"
#include "plan/PlanMatrix.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {

int argInt(int argc, char** argv, int idx, int def) {
    return argc > idx ? std::atoi(argv[idx]) : def;
}

// Ищем "--key=value" в аргументах.
int optInt(int argc, char** argv, const char* key, int def) {
    const size_t klen = std::strlen(key);
    for (int i = 1; i < argc; ++i) {
        if (std::strncmp(argv[i], key, klen) == 0 && argv[i][klen] == '=')
            return std::atoi(argv[i] + klen + 1);
    }
    return def;
}

} // namespace

int main(int argc, char** argv) {
    const int nStrips = argInt(argc, argv, 1, 16);
    const int nSlots  = argInt(argc, argv, 2, 2);
    const int period  = argInt(argc, argv, 3, 64);
    const int nGroups = optInt(argc, argv, "--groups", 4);
    const int nAux    = optInt(argc, argv, "--aux", 2);
    const int nFx     = optInt(argc, argv, "--fx", 2);
    const int nSteps  = optInt(argc, argv, "--blocks", 20000);

    mixg::EngineModel m;
    m.sampleRate = 48000;
    m.period     = period;
    m.stripCount.store(nStrips);
    m.busCount.store(nGroups);
    m.auxCount.store(nAux);
    m.fxCount.store(nFx);
    m.outCount.store(2);

    for (int i = 0; i < nStrips; ++i) {
        auto& s = m.strips[static_cast<size_t>(i)];
        s.active.store(1);
        s.physInput.store(i);
        s.faderDb.value.store(-6.0f);
        s.pan.value.store(i % 2 ? 0.3f : -0.3f);
        // Каналы распределены по сабгруппам.
        if (nGroups > 0) s.groupAssign.store(i % nGroups);
        s.slotCount.store(static_cast<uint8_t>(nSlots));
        for (int k = 0; k < nSlots; ++k) {
            switch (k % 3) {
                case 0: s.slots[static_cast<size_t>(k)].type = "eq8";  break;
                case 1: s.slots[static_cast<size_t>(k)].type = "gate"; break;
                default: s.slots[static_cast<size_t>(k)].type = "comp"; break;
            }
        }
        // Живой кейс: у каждого канала посыл в первый AUX и в первый FX.
        if (nAux > 0) {
            s.sends[mixg::kAuxBase].value.store(-9.0f);
            s.sendPre[mixg::kAuxBase].store(1);
        }
        if (nFx > 0) s.sends[mixg::kFxBase].value.store(-12.0f);
    }

    for (int b = 0; b < nGroups; ++b) {
        auto& x = m.buses[static_cast<size_t>(b)];
        x.name = "BUS";
        x.active.store(1);
        x.outTarget.store(0);
    }
    for (int a = 0; a < nAux; ++a) m.auxes[static_cast<size_t>(a)].active.store(1);
    for (int f = 0; f < nFx; ++f)  m.fx[static_cast<size_t>(f)].active.store(1);

    m.outs[0].physOutput.store(0);
    m.outs[0].enabled[mixg::outSrcMasterL(0)].store(1);
    m.outs[1].physOutput.store(1);
    m.outs[1].enabled[mixg::outSrcMasterR(0)].store(1);
    m.bumpRevision();

    mixg::PlanCompiler compiler;
    std::string err;
    auto plan = compiler.compile(m, nullptr, &err);
    if (!plan) {
        std::printf("compile failed: %s\n", err.c_str());
        return 1;
    }

    // Буферы: по одному на канал + два выхода.
    std::vector<std::vector<float>> in(static_cast<size_t>(nStrips), std::vector<float>(period));
    for (size_t c = 0; c < in.size(); ++c)
        for (int i = 0; i < period; ++i)
            in[c][static_cast<size_t>(i)] = 0.2f * std::sin(0.05f * static_cast<float>(i + c * 7));

    std::vector<float> o0(period), o1(period);
    std::vector<const float*> ip(static_cast<size_t>(nStrips));
    for (int i = 0; i < nStrips; ++i) ip[static_cast<size_t>(i)] = in[static_cast<size_t>(i)].data();
    float* op[2] = { o0.data(), o1.data() };

    // Прогрев: JIT для плагинов и стабилизация кэша.
    for (int b = 0; b < 200; ++b) plan->run(ip.data(), nStrips, op, 2, period);

    double total = 0.0, worst = 0.0;
    using clk = std::chrono::steady_clock;
    for (int b = 0; b < nSteps; ++b) {
        const auto t0 = clk::now();
        plan->run(ip.data(), nStrips, op, 2, period);
        const auto t1 = clk::now();
        const double us = std::chrono::duration<double, std::micro>(t1 - t0).count();
        total += us;
        if (us > worst) worst = us;
    }

    const double avg = total / nSteps;
    const double budget = 1.0e6 * period / 48000.0;
    std::printf("MIX.G bench: %d strips, %d slots, %d groups, %d aux, %d fx, period %d\n",
                nStrips, nSlots, nGroups, nAux, nFx, period);
    std::printf("  avg: %7.2f us   worst: %7.2f us   budget: %.2f us\n", avg, worst, budget);
    std::printf("  load: avg %.2f%%   worst %.2f%%\n", 100.0 * avg / budget, 100.0 * worst / budget);
    std::printf("  latency: %.2f ms (period) + плюс PDC плана %d сэмплов\n",
                1000.0 * period / 48000.0, plan->latencySamples);
    return 0;
}
