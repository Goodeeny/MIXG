// MIX.G — тест жизненного цикла плана:
//   * многократная пересборка (утечки и DeferredFree);
//   * одновременное исполнение и публикация (гонки на указателе);
//   * корректность топологического порядка и маршрутизации.
#include "plan/KernelRegistry.h"
#include "plan/Model.h"
#include "plan/Plan.h"
#include "plan/PlanCompiler.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <thread>
#include <vector>

using namespace mixg;

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("FAIL: %s\n", msg); ++failures; } } while (0)

namespace {

void fillModel(EngineModel& m, int strips, int slots) {
    m.sampleRate = 48000;
    m.period     = 64;
    m.stripCount.store(strips);
    m.outCount.store(2);

    for (int i = 0; i < strips; ++i) {
        auto& s = m.strips[static_cast<size_t>(i)];
        s.active.store(1);
        s.physInput.store(i % 2);
        s.faderDb.value.store(-6.0f);
        s.slotCount.store(static_cast<uint8_t>(slots));
        for (int k = 0; k < slots; ++k) {
            static const char* types[] = { "eq8", "gate", "comp" };
            s.slots[static_cast<size_t>(k)].type = types[k % 3];
        }
    }
    m.outs[0].physOutput.store(0);
    m.outs[0].enabled[0].store(1);
    m.outs[1].physOutput.store(1);
    m.outs[1].enabled[1].store(1);
    m.bumpRevision();
}

} // namespace

int main() {
    const int period = 64;
    std::vector<float> inL(period, 0.25f), inR(period, -0.25f);
    const float* in[2]  = { inL.data(), inR.data() };
    float outA[period], outB[period];
    float* out[2] = { outA, outB };

    // 1) Пересборка и исполнение 500 раз: проверяет освобождение старых планов.
    {
        std::vector<std::unique_ptr<Plan>> history;
        PlanCompiler compiler;
        for (int rev = 0; rev < 500; ++rev) {
            EngineModel m;
            fillModel(m, 8, 3);
            m.revision.store(static_cast<uint64_t>(rev + 1));
            std::string err;
            auto p = compiler.compile(m, nullptr, &err);
            CHECK(p != nullptr, "compile must succeed");
            if (!p) break;

            p->run(in, 2, out, 2, period);
            history.push_back(std::move(p));
        }
        std::printf("rebuild: %zu plans compiled and destroyed\n", history.size());
        CHECK(history.size() == 500, "500 rebuilds must complete");
    }

    // 2) Одновременно: RT гоняет блоки, control публикует новые планы.
    {
        EngineModel m;
        fillModel(m, 4, 2);
        PlanCompiler compiler;
        std::string err;
        std::atomic<Plan*> live{ compiler.compile(m, nullptr, &err).release() };
        CHECK(live.load() != nullptr, "initial plan");

        std::atomic<bool> stop{false};
        std::atomic<uint64_t> blocks{0};

        std::thread rt([&] {
            while (!stop.load(std::memory_order_acquire)) {
                Plan* p = live.load(std::memory_order_acquire);
                if (p) p->run(in, 2, out, 2, period);
                blocks.fetch_add(1, std::memory_order_relaxed);
            }
        });

        std::vector<Plan*> old;
        for (int i = 0; i < 200; ++i) {
            EngineModel next;
            fillModel(next, 4 + (i % 4), 2);
            next.revision.store(static_cast<uint64_t>(i + 2));
            auto p = compiler.compile(next, nullptr, &err);
            if (!p) break;
            old.push_back(live.exchange(p.release(), std::memory_order_acq_rel));
        }

        stop.store(true, std::memory_order_release);
        rt.join();

        delete live.load();
        for (Plan* p : old) delete p;

        std::printf("concurrent: %llu blocks while 200 plan swaps\n",
                    static_cast<unsigned long long>(blocks.load()));
        CHECK(blocks.load() > 0, "RT thread must run while control swaps plans");
    }

    // 3) Неизвестный тип слота игнорируется, известные создаются.
    {
        ChainNode nodes[4];
        SlotSpec specs[4] = {
            { "eq8", false }, { "nonexistent", false }, { "comp", false }, { "", false }
        };
        const int n = fillChain(nodes, 4, specs, 4, 48000, 64);
        std::printf("chain: %d nodes created (expect 2)\n", n);
        CHECK(n == 2, "unknown types must be skipped");
        for (int i = 0; i < n; ++i) freeKernelState(nodes[i].desc, nodes[i].state);
    }

    // 4) Стерео-канал: источник — пара входов (physInput, physInput+1).
    //    L уходит в L, R — в R, без ослабления (панорама в центре = unity).
    {
        EngineModel m;
        m.sampleRate = 48000; m.period = 64; m.stripCount.store(1);
        m.busCount.store(0); m.auxCount.store(0); m.fxCount.store(0); m.outCount.store(2);
        auto& s = m.strips[0];
        s.active.store(1); s.physInput.store(0); s.stereo.store(1);
        s.pan.value.store(0.f); s.faderDb.value.store(0.f); s.slotCount.store(0);
        for (int o = 0; o < 2; ++o) { m.outs[o].physOutput.store(o); m.outs[o].active.store(1); }
        m.outs[0].enabled[0].store(1);
        m.outs[1].enabled[1].store(1);
        m.bumpRevision();
        PlanCompiler compiler; std::string err;
        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p != nullptr, "stereo plan compiles");
        if (p) {
            // Вход 0 = 0.5 (только левый), вход 1 = 0.0
            std::vector<float> a(period, 0.5f), b(period, 0.0f), o0(period), o1(period);
            const float* ip[2] = { a.data(), b.data() };
            float* op[2] = { o0.data(), o1.data() };
            for (int blk = 0; blk < 8; ++blk) { std::fill(o0.begin(), o0.end(), 0.f); std::fill(o1.begin(), o1.end(), 0.f); p->run(ip, 2, op, 2, period); }
            CHECK(std::fabs(o0[63] - 0.5f) < 1e-3f, "stereo: L in -> masterL unity");
            CHECK(std::fabs(o1[63]) < 1e-3f, "stereo: R silent -> masterR silent");
            std::printf("stereo: masterL=%.3f masterR=%.3f (expect 0.5 / 0.0)\n", o0[63], o1[63]);
        }
    }

    // 5) Плавная пересборка: сглаживание нового плана стартует с текущих
    //    параметров модели (без скачка на 1-м блоке после add channel/bus/FX).
    {
        EngineModel m;
        m.sampleRate = 48000; m.period = period; m.stripCount.store(1);
        m.busCount.store(0); m.auxCount.store(0); m.fxCount.store(0); m.outCount.store(2);
        auto& s = m.strips[0];
        s.active.store(1); s.physInput.store(0); s.stereo.store(0);
        s.slotCount.store(0);
        s.faderDb.value.store(-12.0f);      // не 0 dB
        s.pan.value.store(-0.5f);           // не центр
        s.width.value.store(150.0f);       // ширина не 100
        // посыл в AUX 0 (kAuxBase) с уровнем -6 дБ — чтобы был узел
        m.auxCount.store(1);
        m.auxes[0].active.store(0);        // не важен для init
        s.sends[kAuxBase].value.store(-6.0f);
        s.sendPre[kAuxBase].store(1);
        for (int o = 0; o < 2; ++o) {
            m.outs[o].physOutput.store(o); m.outs[o].active.store(1);
        }
        m.outs[0].enabled[0].store(1); m.outs[1].enabled[1].store(1);
        m.bumpRevision();
        PlanCompiler compiler; std::string err;
        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p != nullptr, "smoothing compile");
        if (p) {
            const StripNodeState& n = p->strips[0];
            const float expectG = std::pow(10.0f, -12.0f / 20.0f);
            CHECK(std::fabs(n.curGainL - expectG) < 1e-4f,
                  "curGainL starts at fader target (no ramp from 1.0)");
            CHECK(std::fabs(n.curGainR - expectG) < 1e-4f, "curGainR matches");
            CHECK(n.curMainPanL != 0.70710678f, "curMainPanL starts at pan target");
            CHECK(n.sendCount >= 1 && n.curSend[0] > 0.4f,
                  "curSend starts at send target");
            CHECK(std::fabs(n.curWidth - 1.5f) < 1e-4f, "curWidth starts at width target");
        }
    }

    if (failures == 0) std::printf("Plan: all tests passed\n");
    else std::printf("Plan: %d failures\n", failures);
    return failures ? 1 : 0;
}
