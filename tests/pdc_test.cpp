// MIX.G — тест PDC (компенсации задержки плана) и ядра delay.
//   * стрип без задержки и стрип с ядром delay 10 мс приходят в фазе;
//   * суммарная задержка системы равна задержке самой длинной ветки;
//   * ядро delay точно задерживает на заданное число сэмплов.
#include "plan/KernelRegistry.h"
#include "plan/Plan.h"
#include "plan/PlanCompiler.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace mixg;

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("FAIL: %s\n", msg); ++failures; } } while (0)

namespace {

constexpr int kBlock = 64;

void fillModel(EngineModel& m, int delayMs) {
    m.sampleRate = 48000;
    m.period     = kBlock;
    m.stripCount.store(2);
    m.outCount.store(1);

    for (int i = 0; i < 2; ++i) {
        auto& s = m.strips[static_cast<size_t>(i)];
        s.active.store(1);
        s.physInput.store(i);
        s.pan.value.store(0.0f);
        s.faderDb.value.store(0.0f);
        s.slotCount.store(0);
    }
    if (delayMs > 0) {
        m.strips[1].slotCount.store(1);
        m.strips[1].slots[0].type = "delay";
        m.strips[1].slots[0].values[0].value.store(static_cast<float>(delayMs));
        m.strips[1].slots[0].valueCount.store(1);
    }
    m.outs[0].physOutput.store(0);
    m.outs[0].enabled[0].store(1);
    m.bumpRevision();
}

// Одинаковый импульс в оба входа; возвращает N отсчётов выхода.
std::vector<float> runImpulse(Plan& p, float amplitude, int blocks) {
    std::vector<float> out(static_cast<size_t>(blocks) * kBlock, 0.0f);
    std::vector<float> inL(kBlock, 0.0f), inR(kBlock, 0.0f);
    const float* ip[2] = { inL.data(), inR.data() };
    for (int b = 0; b < blocks; ++b) {
        std::fill(inL.begin(), inL.end(), 0.0f);
        std::fill(inR.begin(), inR.end(), 0.0f);
        if (b == 0) { inL[0] = amplitude; inR[0] = amplitude; }
        float* op[1] = { out.data() + static_cast<size_t>(b) * kBlock };
        p.run(ip, 2, op, 1, kBlock);
    }
    return out;
}

} // namespace

int main() {
    PlanCompiler compiler;
    std::string err;

    // 1) Ядро delay: точная задержка 10 мс.
    {
        const KernelDesc* desc = findNativeKernel("delay");
        CHECK(desc != nullptr, "delay kernel registered");
        void* st = desc ? makeKernelState(desc, 48000) : nullptr;
        if (st) {
            const float vals[1] = { 10.0f };  // 480 сэмплов
            desc->set(st, vals, false);
            std::vector<float> L(1024, 0.0f), R(1024, 0.0f);
            L[0] = R[0] = 1.0f;
            ScParams sc{};
            desc->process(st, L.data(), R.data(), static_cast<PFrames>(1024), sc);
            CHECK(std::fabs(desc->latency(st) - 480) <= 1, "delay: latency reports 480");
            const int d = desc->latency(st);
            CHECK(d > 0 && d < 1024, "delay: latency in range");
            CHECK(std::fabs(L[static_cast<size_t>(d)] - 1.0f) < 1e-5f, "delay: impulse at d");
            CHECK(std::fabs(R[static_cast<size_t>(d)] - 1.0f) < 1e-5f, "delay: R impulse at d");
            freeKernelState(desc, st);
        }
    }

    // 2) PDC: стрип 0 без задержки, стрип 1 с ядром delay 10 мс.
    {
        EngineModel m;
        fillModel(m, 10);
        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p != nullptr, "compile with delay");
        if (!p) return 1;

        const int d = p->strips[1].ownLatency;
        CHECK(d > 0, "delay chain contributes latency");
        CHECK(p->strips[0].pdc.L.delay == d, "shorter strip is delayed to match");
        CHECK(p->strips[1].pdc.L.delay == 0, "longest strip gets no extra delay");
        CHECK(p->latencySamples == d, "system latency = max branch");

        // Фейдер раморится с нуля на первом блоке (анти-клик), поэтому
        // пик меньше единицы: он проявляется как сумма в отсчёте задержки.
        const auto out = runImpulse(*p, 0.5f, 32);
        float peak = 0.0f;
        int peakAt = 0;
        for (size_t i = 0; i < out.size(); ++i) {
            if (std::fabs(out[i]) > peak) { peak = std::fabs(out[i]); peakAt = static_cast<int>(i); }
        }
        CHECK(peakAt == d, "impulse lands exactly on PDC delay");
        CHECK(peak > 0.45f, "both branches sum in phase at the delayed sample");
    }

    // 3) Без задержек в цепочках PDC ничего не съедает.
    {
        EngineModel m;
        fillModel(m, 0);
        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p != nullptr, "compile without delay");
        if (p) {
            CHECK(p->latencySamples == 0, "no latency without delay kernels");
            CHECK(p->strips[0].pdc.L.delay == 0, "no PDC on first strip");
            CHECK(p->strips[1].pdc.L.delay == 0, "no PDC on second strip");
            const auto out = runImpulse(*p, 0.5f, 1);
            CHECK(out[0] > 0.4f, "unity: output at sample 0");
        }
    }

    if (failures == 0) std::printf("Pdc: all tests passed\n");
    else std::printf("Pdc: %d failures\n", failures);
    return failures ? 1 : 0;
}
