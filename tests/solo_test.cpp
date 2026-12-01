// MIX.G — тест соло.
//   * соло стрипа приглушает остальные, а не глушит;
//   * два соло не отменяют друг друга (счётчик, а не флаг);
//   * явный mute сильнее соло;
//   * приглушение настраивается (solo_attn_db);
//   * соло не требует пересборки плана.
#include "control/FastPath.h"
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

void fillModel(EngineModel& m, int strips) {
    m.sampleRate = 48000;
    m.period     = kBlock;
    m.stripCount.store(strips);
    m.outCount.store(1);

    for (int i = 0; i < strips; ++i) {
        auto& s = m.strips[static_cast<size_t>(i)];
        s.active.store(1);
        s.physInput.store(i);
        s.pan.value.store(0.0f);   // центр: constant-power 0.707
        s.faderDb.value.store(0.0f);
        s.slotCount.store(0);
    }
    m.outs[0].physOutput.store(0);
    m.outs[0].enabled[0].store(1);
    m.bumpRevision();
}

// Постоянный сигнал v в один из входов; остальные входы — тишина.
// Возвращает выход в конце блока.
float runFromInput(Plan& p, int input, float v, int blocks = 12) {
    std::vector<float> a(kBlock, 0.0f), b(kBlock, 0.0f), c(kBlock, 0.0f), out(kBlock, 0.0f);
    std::vector<float>* arr[3] = { &a, &b, &c };
    if (input >= 0 && input < 3) std::fill(arr[input]->begin(), arr[input]->end(), v);
    const float* ip[3] = { a.data(), b.data(), c.data() };
    float*       op[1] = { out.data() };
    for (int n = 0; n < blocks; ++n) p.run(ip, 3, op, 1, kBlock);
    return out[kBlock - 1];
}

} // namespace

int main() {
    PlanCompiler compiler;
    std::string err;

    // 1) Без соло оба стрипа звучат.
    {
        EngineModel m;
        fillModel(m, 2);
        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p != nullptr, "compile");
        if (!p) return 1;

        const float y0 = runFromInput(*p, 0, 0.5f);
        const float y1 = runFromInput(*p, 1, 0.5f);
        CHECK(y0 > 0.3f && y1 > 0.3f, "both strips audible without solo");
    }

    // 2) Соло стрипа 0: он звучит в полную, стрип 1 приглушён на -20 дБ.
    {
        EngineModel m;
        fillModel(m, 2);
        m.master.soloAttnDb.store(-20.0f);
        auto p = compiler.compile(m, nullptr, &err);
        if (!p) { CHECK(false, "compile solo"); return 1; }

        CHECK(storeStripParam(p.get(), 0, "solo", 1.0f), "solo stored");
        CHECK(p->master.soloCount.load() == 1, "solo count = 1");

        const float y0 = runFromInput(*p, 0, 0.5f);
        const float y1 = runFromInput(*p, 1, 0.5f);
        CHECK(std::fabs(y0 - 0.5f * 0.70710678f) < 5e-3f, "soloed strip at unity");
        CHECK(std::fabs(y1 - 0.5f * 0.70710678f * 0.1f) < 5e-3f,
              "non-soloed strip attenuated by -20 dB, not muted");
        CHECK(y1 > 0.0f, "attenuation, not silence (Ardour behaviour)");
    }

    // 3) Два соло: оба звучат в полную.
    {
        EngineModel m;
        fillModel(m, 3);
        auto p = compiler.compile(m, nullptr, &err);
        if (!p) { CHECK(false, "compile"); return 1; }

        storeStripParam(p.get(), 0, "solo", 1.0f);
        storeStripParam(p.get(), 2, "solo", 1.0f);
        CHECK(p->master.soloCount.load() == 2, "two solos counted");

        const float y0 = runFromInput(*p, 0, 0.5f);
        const float y2 = runFromInput(*p, 2, 0.5f);
        const float y1 = runFromInput(*p, 1, 0.5f);
        CHECK(std::fabs(y0 - 0.5f * 0.70710678f) < 5e-3f, "first solo strip at unity");
        CHECK(std::fabs(y2 - 0.5f * 0.70710678f) < 5e-3f, "second solo strip at unity");
        CHECK(y1 < y0 * 0.5f, "third strip attenuated");
    }

    // 4) Снять соло: приглушение уходит.
    {
        EngineModel m;
        fillModel(m, 2);
        m.master.soloAttnDb.store(-20.0f);   // приглушение не-соло
        auto p = compiler.compile(m, nullptr, &err);
        if (!p) { CHECK(false, "compile"); return 1; }

        storeStripParam(p.get(), 0, "solo", 1.0f);
        const float muted = runFromInput(*p, 1, 0.5f);
        storeStripParam(p.get(), 0, "solo", 0.0f);
        CHECK(p->master.soloCount.load() == 0, "solo count back to 0");
        const float full = runFromInput(*p, 1, 0.5f);
        // -20 дБ = 0.1: после снятия соло громкость ровно в 10 раз больше.
        const float ratio = full / (muted > 1e-9f ? muted : 1e-9f);
        CHECK(std::fabs(ratio - 10.0f) < 0.2f, "solo release restores level (x10)");
    }

    // 5) Явный mute сильнее соло: соло-стрип с mute молчит.
    {
        EngineModel m;
        fillModel(m, 2);
        auto p = compiler.compile(m, nullptr, &err);
        if (!p) { CHECK(false, "compile"); return 1; }

        storeStripParam(p.get(), 0, "solo", 1.0f);
        storeStripParam(p.get(), 0, "mute", 1.0f);
        const float y0 = runFromInput(*p, 0, 0.5f);
        CHECK(std::fabs(y0) < 1e-4f, "explicit mute wins over solo");
    }

    // 6) Соло без пересборки: revision не меняется.
    {
        EngineModel m;
        fillModel(m, 2);
        auto p = compiler.compile(m, nullptr, &err);
        if (!p) { CHECK(false, "compile"); return 1; }

        const uint64_t rev = p->revision;
        storeStripParam(p.get(), 0, "solo", 1.0f);
        CHECK(p->revision == rev, "solo must not bump plan revision");
    }

    // 7) Соло шины приглушает другие шины.
    {
        EngineModel m;
        fillModel(m, 1);
        m.busCount.store(2);
        m.buses[0].active.store(1);
        m.buses[1].active.store(1);
        m.strips[0].sends[0].value.store(0.0f);   // в bus0
        m.strips[0].sends[1].value.store(0.0f);   // в bus1
        m.strips[0].mainSend.store(0);            // только посылы
        m.bumpRevision();

        auto p = compiler.compile(m, nullptr, &err);
        if (!p) { CHECK(false, "compile buses"); return 1; }

        CHECK(storeBusParam(p.get(), 0, "solo", 1.0f), "bus solo stored");
        CHECK(p->master.soloCount.load() == 1, "bus solo counted");
        CHECK(p->buses[0].solo.load() == 1, "bus 0 solo flag set");
    }

    if (failures == 0) std::printf("Solo: all tests passed\n");
    else std::printf("Solo: %d failures\n", failures);
    return failures ? 1 : 0;
}
