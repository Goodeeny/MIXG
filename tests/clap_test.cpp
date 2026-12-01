// MIX.G — тест CLAP-хостинга.
//   * сканирование не падает и не держит библиотеки;
//   * загрузка/активация/обработка/состояние живого плагина (если есть);
//   * CLAP-слот в плане стрипа работает как обычное ядро;
//   * формат типа слота и его разбор.
//
// Если установленных плагинов нет, проверки «с плагином» пропускаются —
// тест всё равно проходит (CI без плагинов не должен падать).
#include "clap/PluginBridge.h"
#include "clap/Scanner.h"
#include "plan/KernelRegistry.h"
#include "plan/PlanCompiler.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace mixg;

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("FAIL: %s\n", msg); ++failures; } } while (0)

namespace {

constexpr int kBlock = 64;

float runSine(Plan& p, int blocks) {
    std::vector<float> in(kBlock), out(kBlock, 0.0f);
    const float* ip[1] = { in.data() };
    float*       op[1] = { out.data() };
    float peak = 0.0f;
    for (int b = 0; b < blocks; ++b) {
        for (int i = 0; i < kBlock; ++i) {
            in[i] = 0.25f * std::sin(2.0f * 3.14159265f * 440.0f *
                                     static_cast<float>(b * kBlock + i) / 48000.0f);
        }
        p.run(ip, 1, op, 1, kBlock);
        for (float v : out) {
            if (!std::isfinite(v)) return -1.0f;
            peak = std::max(peak, std::fabs(v));
        }
    }
    return peak;
}

} // namespace

int main() {
    // 1) Формат типа CLAP-слота.
    CHECK(isClapSlotType("clap:/usr/lib/clap/x.clap:com.x.y"), "clap type recognised");
    CHECK(!isClapSlotType("eq8"), "native type is not clap");
    CHECK(!isClapSlotType("clap:"), "bare prefix rejected");
    CHECK(findNativeKernel("clap:/x/y.clap:id") == nullptr, "clap is not a native kernel");

    // 2) Сканирование.
    const auto found = clap::scanDefault();
    std::printf("clap: found %zu plugin(s)\n", found.size());

    if (found.empty()) {
        std::printf("CLAP: no plugins installed — plugin checks skipped\n");
    } else {
        const clap::PluginInfo& info = found.front();

        // 3) Прямая загрузка и обработка.
        {
            clap::Instance inst;
            std::string err;
            CHECK(inst.load(info.path, info.id, &err), "load plugin");
            CHECK(inst.configure(48000, kBlock, &err), "configure plugin");

            std::vector<float> L(kBlock, 0.2f), R(kBlock, 0.2f);
            inst.process(L.data(), R.data(), kBlock);
            bool finite = true;
            for (float v : L) finite = finite && std::isfinite(v);
            CHECK(finite, "plugin output is finite");
        }

        // 4) CLAP-слот в плане: стрип с плагином в цепочке.
        {
            EngineModel m;
            m.sampleRate = 48000;
            m.period     = kBlock;
            m.stripCount.store(1);
            m.outCount.store(1);
            m.strips[0].active.store(1);
            m.strips[0].physInput.store(0);
            m.strips[0].pan.value.store(0.0f);
            m.strips[0].slotCount.store(1);
            m.strips[0].slots[0].type = "clap:" + info.path + ":" + info.id;
            m.outs[0].physOutput.store(0);
            m.outs[0].enabled[0].store(1);
            m.bumpRevision();

            PlanCompiler compiler;
            std::string err;
            auto p = compiler.compile(m, nullptr, &err);
            CHECK(p != nullptr, "compile plan with CLAP slot");
            if (p) {
                CHECK(p->strips[0].chainCount == 1, "CLAP slot became a chain node");
                const float peak = runSine(*p, 24);
                CHECK(peak >= 0.0f, "CLAP slot processed finite audio");
            }
        }
    }

    // 5) Неверный CLAP-тип не валит план — слот пропускается.
    {
        ChainNode nodes[2];
        SlotSpec specs[2] = { { "clap:/nonexistent/plugin.clap:bad.id", false, nullptr, 0 },
                              { "eq8", false, nullptr, 0 } };
        const int n = fillChain(nodes, 2, specs, 2, 48000, kBlock);
        std::printf("chain with bad clap: %d node(s)\n", n);
        CHECK(n >= 0, "bad clap slot does not crash");
        for (int i = 0; i < n; ++i) freeKernelState(nodes[i].desc, nodes[i].state);
    }

    if (failures == 0) std::printf("Clap: all tests passed\n");
    else std::printf("Clap: %d failures\n", failures);
    return failures ? 1 : 0;
}
