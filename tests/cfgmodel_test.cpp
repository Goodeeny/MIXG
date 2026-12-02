// MIX.G — тест модели CFG: то, что меняет /api/entity/update.
//
// Проверяем инварианты, на которые опирается API:
//   * имя — метаданные, пересборка не нужна;
//   * вход/группа — структура, после изменения план маршрутизации верен;
//   * индекс группы валидируется по busCount (мусор не проходит).
//
// Сам HTTP-слой тонкий, поэтому логика проверяется на модели+компиляторе —
// так тест ловит ошибки компиляции плана, а не текста JSON.
#include "control/Session.h"
#include "plan/PlanCompiler.h"
#include "plan/PlanRouting.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace mixg;

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); ++failures; } } while (0)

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
    }
    for (int b = 0; b < buses; ++b) {
        auto& x = m.buses[static_cast<size_t>(b)];
        x.active.store(1);
        x.outTarget.store(0);      // в мастер
    }
    m.outs[0].physOutput.store(0);
    m.outs[0].enabled[0].store(1);
    m.bumpRevision();
}
} // namespace

int main() {
    // 1) Имя — только метаданные: план компилируется, имя в модели.
    {
        Session s;
        EngineModel& m = s.model();
        baseModel(m, 1, 0);
        m.strips[0].name = "Kick";
        PlanCompiler c;
        std::string err;
        auto p = c.compile(m, nullptr, &err);
        CHECK(p != nullptr, "compile after rename");
        CHECK(m.strips[0].name == "Kick", "name stored in model");
    }

    // 2) Вход: смена physInput перенаправляет источник сигнала.
    {
        EngineModel m;
        baseModel(m, 1, 0);
        m.strips[0].physInput.store(5);

        PlanCompiler c;
        std::string err;
        auto p = c.compile(m, nullptr, &err);
        CHECK(p != nullptr, "compile after input change");
        CHECK(p->strips[0].physInput == 5, "input index reaches plan");

        // Сигнал идёт только с канала 5.
        std::vector<float> in0(kBlock, 0.0f), in5(kBlock, 0.5f), out(kBlock, 0.0f);
        const float* ip[6] = { in0.data(), nullptr, nullptr, nullptr, nullptr, in5.data() };
        float* op[1] = { out.data() };
        for (int b = 0; b < 10; ++b) { std::fill(out.begin(), out.end(), 0.0f); p->run(ip, 6, op, 1, kBlock); }
        CHECK(out[kBlock - 1] > 0.3f, "signal taken from the new input");
    }

    // 3) Группа: назначение main в сабгруппу проходит и влияет на уровень.
    {
        EngineModel m;
        baseModel(m, 1, 1);
        m.strips[0].groupAssign.store(0);
        m.buses[0].faderDb.value.store(-6.0f);

        PlanCompiler c;
        std::string err;
        auto p = c.compile(m, nullptr, &err);
        CHECK(p != nullptr, "compile with group assign");
        if (p) {
            CHECK(p->strips[0].mainIn == 0, "main routed into bus 0");

            std::vector<float> in(kBlock, 0.5f), out(kBlock, 0.0f);
            const float* ip[1] = { in.data() };
            float* op[1] = { out.data() };
            for (int b = 0; b < 10; ++b) { std::fill(out.begin(), out.end(), 0.0f); p->run(ip, 1, op, 1, kBlock); }
            const float expected = 0.5f * 0.70710678f * 0.501187f;   // центр × −6 дБ
            CHECK(std::fabs(out[kBlock - 1] - expected) < 5e-3f,
                  "signal passes through the assigned subgroup fader");
        }
    }

    // 4) Мусорный индекс группы отвергается (как 400 в API).
    {
        EngineModel m;
        baseModel(m, 1, 1);
        m.strips[0].groupAssign.store(7);    // шин всего одна

        PlanCompiler c;
        std::string err;
        auto p = c.compile(m, nullptr, &err);
        CHECK(p == nullptr, "out-of-range group is rejected by compiler");
    }

    // 5) Фаза: инверсия полярности меняет знак выходного сигнала.
    {
        auto render = [](bool phase, float inputDb) {
            EngineModel m;
            baseModel(m, 1, 0);
            m.strips[0].phase.store(phase ? 1 : 0);
            m.strips[0].inputDb.value.store(inputDb);
            PlanCompiler c;
            std::string err;
            auto p = c.compile(m, nullptr, &err);
            if (!p) return -999.0f;
            std::vector<float> in(kBlock, 0.5f), out(kBlock, 0.0f);
            const float* ip[1] = { in.data() };
            float* op[1] = { out.data() };
            for (int b = 0; b < 10; ++b) { std::fill(out.begin(), out.end(), 0.0f); p->run(ip, 1, op, 1, kBlock); }
            return out[kBlock - 1];
        };

        const float normal = render(false, 0.0f);
        const float phased = render(true, 0.0f);
        CHECK(normal > 0.3f, "normal polarity is positive");
        CHECK(phased < -0.3f, "phase invert flips the sign");
        CHECK(std::fabs(normal + phased) < 1e-4f, "invert is exact negation");

        // inputDb: +6 дБ — ровно вдвое.
        const float boosted = render(false, 6.0206f);
        CHECK(std::fabs(boosted - normal * 2.0f) < 1e-3f, "inputDb boosts before everything");
    }

    if (failures == 0) std::printf("CfgModel: all tests passed\n");
    else std::printf("CfgModel: %d failures\n", failures);
    return failures ? 1 : 0;
}
