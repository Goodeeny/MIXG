// MIX.G — тест маршрутизации: посылы, группы, порядок шин, обнаружение петель.
#include "plan/Plan.h"
#include "plan/PlanCompiler.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace mixg;

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("FAIL: %s\n", msg); ++failures; } } while (0)

namespace {

constexpr int kBlock = 64;

void baseModel(EngineModel& m, int strips, int buses) {
    m.sampleRate = 48000;
    m.period     = kBlock;
    m.stripCount.store(strips);
    m.busCount.store(buses);
    m.outCount.store(1);

    for (int i = 0; i < strips; ++i) {
        auto& s = m.strips[static_cast<size_t>(i)];
        s.active.store(1);
        s.physInput.store(i);
        s.pan.value.store(0.0f);
        s.faderDb.value.store(0.0f);
        s.slotCount.store(0);
    }
    for (int b = 0; b < buses; ++b) {
        auto& x = m.buses[static_cast<size_t>(b)];
        x.outTarget.store(0);   // в мастер
        x.active.store(1);
    }
    m.outs[0].physOutput.store(0);
    m.outs[0].enabled[0].store(1);
    m.bumpRevision();
}

// Один блок постоянного сигнала; возвращает значение в конце блока.
float runConst(Plan& p, float v, int blocks = 8) {
    std::vector<float> in(kBlock, v), out(kBlock, 0.0f);
    const float* ip[1] = { in.data() };
    float*       op[1] = { out.data() };
    for (int b = 0; b < blocks; ++b) p.run(ip, 1, op, 1, kBlock);
    return out[kBlock - 1];
}

} // namespace

int main() {
    PlanCompiler compiler;
    std::string err;

    // 1) Посыл -6 дБ при 0 dB на шине: сумма = main (0.5) + send (0.5*0.501) = 0.75.
    {
        EngineModel m;
        baseModel(m, 1, 1);
        m.strips[0].sends[0].value.store(-6.0f);
        m.strips[0].sendPre[0].store(0);
        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p != nullptr, "compile with post send");
        if (p) {
            const float y = runConst(*p, 0.5f);
            // -3 дБ панорамы по центру: 0.5 * 0.707 = 0.3536, + посыл 0.3536 * 0.501 = 0.177
            const float expected = 0.5f * 0.70710678f * (1.0f + 0.501187f);
            CHECK(std::fabs(y - expected) < 5e-3f, "post send adds to bus, bus to master");
        }
    }

    // 2) Пре-посыл: не зависит от фейдера (main замьючен, посыл слышен).
    {
        EngineModel m;
        baseModel(m, 1, 1);
        m.strips[0].sends[0].value.store(0.0f);
        m.strips[0].sendPre[0].store(1);
        m.strips[0].faderDb.value.store(-60.0f);   // main глухо
        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p != nullptr, "compile with pre send");
        if (p) {
            const float y = runConst(*p, 0.5f);
            CHECK(y > 0.2f, "pre-fader send survives a muted main fader");
        }
    }

    // 3) Группа: стрип → шина → мастер (mainIn = 0).
    {
        EngineModel m;
        baseModel(m, 1, 1);
        m.strips[0].groupAssign.store(0);
        m.buses[0].faderDb.value.store(-6.0f);
        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p != nullptr, "compile with group");
        if (p) {
            const float y = runConst(*p, 0.5f);
            const float expected = 0.5f * 0.70710678f * 0.501187f;
            CHECK(std::fabs(y - expected) < 5e-3f, "main routed through group fader");
        }
    }

    // 4) Иерархия шин: order — дочерняя раньше родителя.
    {
        EngineModel m;
        baseModel(m, 0, 2);
        m.buses[0].outTarget.store(0);   // bus0 → master
        m.buses[1].outTarget.store(1);   // bus1 → bus0
        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p != nullptr, "compile bus hierarchy");
        if (p) {
            CHECK(p->busOrder.size() == 2, "both buses active");
            if (p->busOrder.size() == 2) {
                CHECK(p->busOrder[0] == 1, "child bus processed before parent");
                CHECK(p->busOrder[1] == 0, "parent bus last");
            }
        }
    }

    // 5) Петля шин отвергается.
    {
        EngineModel m;
        baseModel(m, 0, 2);
        m.buses[0].outTarget.store(1);   // bus0 → bus1
        m.buses[1].outTarget.store(2);   // bus1 → bus0
        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p == nullptr, "bus loop must be rejected");
        CHECK(err == "bus routing loop", "loop error message");
    }

    // 6) Петля через саму себя.
    {
        EngineModel m;
        baseModel(m, 0, 1);
        m.buses[0].outTarget.store(1);   // bus0 → bus0
        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p == nullptr, "self loop rejected");
    }

    if (failures == 0) std::printf("Routing: all tests passed\n");
    else std::printf("Routing: %d failures\n", failures);
    return failures ? 1 : 0;
}
