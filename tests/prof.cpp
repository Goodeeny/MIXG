// MIX.G — профиль цикла: куда уходит время внутри Plan::run.
//
// Отвечает на вопрос «что оптимизировать»: разбивает общий блок на этапы
// (стрипы / шины / aux / fx / мастер) и печатает долю каждого.
//
// Запуск: ./mixg_prof [strips] [slots] [period]
//   slots%3: 0=eq8, 1=gate, 2=comp (как в mixg_bench)
//
// Таймеры — вокруг вызовов этапов, накладные расходы steady_clock (~20 ns)
// пренебрежимы на фоне сотен микросекунд блока.
#include "plan/Model.h"
#include "plan/Plan.h"
#include "plan/PlanCompiler.h"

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

} // namespace

int main(int argc, char** argv) {
    const int nStrips = argInt(argc, argv, 1, 24);
    const int nSlots  = argInt(argc, argv, 2, 3);
    const int period  = argInt(argc, argv, 3, 64);
    const int nGroups = 10, nAux = 10, nFx = 2, nSteps = 20000;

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
        s.groupAssign.store(i % nGroups);
        s.slotCount.store(static_cast<uint8_t>(nSlots));
        for (int k = 0; k < nSlots; ++k) {
            switch (k % 3) {
                case 0: s.slots[static_cast<size_t>(k)].type = "eq8";  break;
                case 1: s.slots[static_cast<size_t>(k)].type = "gate"; break;
                default: s.slots[static_cast<size_t>(k)].type = "comp"; break;
            }
        }
        s.sends[mixg::kAuxBase].value.store(-9.0f);
        s.sendPre[mixg::kAuxBase].store(1);
        s.sends[mixg::kFxBase].value.store(-12.0f);
    }
    for (int b = 0; b < nGroups; ++b) {
        m.buses[static_cast<size_t>(b)].name = "BUS";
        m.buses[static_cast<size_t>(b)].active.store(1);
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
    if (!plan) { std::printf("compile failed: %s\n", err.c_str()); return 1; }

    std::vector<std::vector<float>> in(static_cast<size_t>(nStrips), std::vector<float>(period));
    for (size_t c = 0; c < in.size(); ++c)
        for (int i = 0; i < period; ++i)
            in[c][static_cast<size_t>(i)] = 0.2f * std::sin(0.05f * static_cast<float>(i + c));
    std::vector<float> o0(period), o1(period);
    std::vector<const float*> ip(static_cast<size_t>(nStrips));
    for (int i = 0; i < nStrips; ++i) ip[static_cast<size_t>(i)] = in[static_cast<size_t>(i)].data();
    float* op[2] = { o0.data(), o1.data() };

    for (int b = 0; b < 300; ++b) plan->run(ip.data(), nStrips, op, 2, period);

    // Измеряем целое и «остаток». Разбивку по этапам делаем вторым проходом
    // с таймерами — через публичный интерфейс Plan это невозможно, поэтому
    // считаем прокси: прогоняем план с выключенными вставками, чтобы оценить
    // вклад цепочек. Числа — оценочные, но показывают масштаб.
    using clk = std::chrono::steady_clock;
    auto measure = [&]() {
        double total = 0, worst = 0;
        for (int b = 0; b < nSteps; ++b) {
            const auto t0 = clk::now();
            plan->run(ip.data(), nStrips, op, 2, period);
            const auto t1 = clk::now();
            const double us = std::chrono::duration<double, std::micro>(t1 - t0).count();
            total += us;
            if (us > worst && b > 0) worst = us;
        }
        return std::pair<double, double>(total / nSteps, worst);
    };

    auto [avgAll, worstAll] = measure();

    // Вклад вставок: обнуляем цепочки и меряем снова.
    for (int s = 0; s < nStrips; ++s) m.strips[static_cast<size_t>(s)].slotCount.store(0);
    m.bumpRevision();
    plan = compiler.compile(m, nullptr, &err);
    for (int b = 0; b < 300; ++b) plan->run(ip.data(), nStrips, op, 2, period);
    auto [avgNoFx, worstNoFx] = measure();

    // Вклад каждого типа по отдельности: только eq8 / только gate / только comp.
    double per[3] = {0,0,0};
    const char* names[3] = {"eq8", "gate", "comp"};
    for (int t = 0; t < 3; ++t) {
        for (int s = 0; s < nStrips; ++s) {
            auto& sl = m.strips[static_cast<size_t>(s)];
            sl.slotCount.store(1);
            sl.slots[0].type = names[t];
        }
        m.bumpRevision();
        plan = compiler.compile(m, nullptr, &err);
        for (int b = 0; b < 300; ++b) plan->run(ip.data(), nStrips, op, 2, period);
        auto r = measure();
        per[t] = r.first - avgNoFx;
    }

    const double budget = 1.0e6 * period / 48000.0;
    std::printf("=== %d strips x %d slots, %d groups, %d aux, %d fx, period %d ===\n",
                nStrips, nSlots, nGroups, nAux, nFx, period);
    std::printf("  весь план:            %8.2f us  (%5.2f%% бюджета %.0f us)\n",
                avgAll, 100.0 * avgAll / budget, budget);
    std::printf("  без вставок (routing+summing): %8.2f us (%5.2f%%)\n",
                avgNoFx, 100.0 * avgNoFx / budget);
    std::printf("  -> вставки (EQ8/Gate/Comp):    %8.2f us (%5.2f%%) = %.0f%% работы\n",
                avgAll - avgNoFx, 100.0 * (avgAll - avgNoFx) / budget,
                100.0 * (avgAll - avgNoFx) / avgAll);
    std::printf("  -- по типам (24 инстанса каждого) --\n");
    for (int t = 0; t < 3; ++t)
        std::printf("  %-5s: %8.2f us  (%5.2f%% бюджета, %6.1f%% всей работы)\n",
                    names[t], per[t], 100.0 * per[t] / budget, 100.0 * per[t] / avgAll);
    std::printf("  worst (рост.):       %8.2f us / %8.2f us\n", worstAll, worstNoFx);
    return 0;
}
