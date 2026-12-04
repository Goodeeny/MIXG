// MIX.G — тест роутинга сайдчейна.
//
// Проверяем главное свойство: ключ РЕАЛЬНО доходит до ядра, выровнен по PDC
// и переключает обработку. Отдельно — топосортировка каналов (источник
// обязан отработать раньше приёмника) и домены.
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

void baseModel(EngineModel& m, int strips) {
    m.sampleRate = 48000;
    m.period     = kBlock;
    m.stripCount.store(strips);
    m.busCount.store(0);
    m.outCount.store(1);

    for (int i = 0; i < strips; ++i) {
        auto& s = m.strips[static_cast<size_t>(i)];
        s.active.store(1);
        s.physInput.store(i);
        s.pan.value.store(0.0f);
        s.faderDb.value.store(0.0f);
        s.slotCount.store(0);
        s.mainSend.store(1);
    }
    m.outs[0].physOutput.store(0);
    m.outs[0].enabled[0].store(1);
}

// Компрессор в слоте 0 канала ch с внешним ключом от source.
void addScComp(EngineModel& m, int ch, int source, float threshold) {
    auto& s = m.strips[static_cast<size_t>(ch)];
    auto& slot = s.slots[0];
    slot.resetSidechain();
    slot.type = "comp";
    slot.bypass.store(0);
    // Параметры comp: threshold, ratio, attack, release, makeup, knee, hold, detect.
    const int nv = 8;
    const float vals[nv] = { threshold, 4.0f /*ratio*/, 5.0f /*attack*/,
                             100.0f /*release*/, 0.0f /*makeup*/, 6.0f /*knee*/,
                             0.0f /*hold*/, 0.0f /*detect*/ };
    for (int q = 0; q < nv; ++q) slot.values[q].value.store(vals[q]);
    slot.valueCount.store(nv);
    slot.scEnabled.store(1);
    slot.scSource.store(source);
    slot.scDomain.store(kScDomainStrip);
    s.slotCount.store(1);
}

// Прогон блока: in — входы, возвращает выход master (моно-сумму).
float runOne(Plan& p, const std::vector<float>& c0,
             const std::vector<float>& c1) {
    const float* ip[2] = { c0.data(), c1.data() };
    std::vector<float> out(kBlock, 0.0f);
    float* op[1] = { out.data() };
    p.run(ip, 2, op, 1, kBlock);
    return out[0];
}

} // namespace

int main() {
    PlanCompiler compiler;
    std::string err;

    // 1) Компрессор на канале 1 слушает ключ с канала 0.
    //    Канал 0 подавлен (main выключен), поэтому в выход идёт только канал 1.
    //    Тихий ключ → канал 1 проходит без подавления.
    //    Громкий ключ  → канал 1 подавлен.
    {
        EngineModel m;
        baseModel(m, 2);
        m.strips[0].mainSend.store(0);   // ключ не слышен в выходе
        addScComp(m, 1, /*source=*/0, /*threshold=*/-20.0f);
        m.bumpRevision();

        // Тихий ключ: -60 дБ.
        const float quiet = 0.001f;
        const float loud  = 0.8f;
        const float sig   = 0.25f;

        auto pQuiet = compiler.compile(m, nullptr, &err);
        CHECK(pQuiet != nullptr, "plan with quiet sidechain compiles");
        if (!pQuiet) { std::printf("err: %s\n", err.c_str()); return 1; }

        float outQuiet = 0.0f;
        for (int b = 0; b < 20; ++b) {
            std::vector<float> c0(kBlock, quiet), c1(kBlock, sig);
            outQuiet = runOne(*pQuiet, c0, c1);
        }

        auto pLoud = compiler.compile(m, nullptr, &err);
        CHECK(pLoud != nullptr, "plan with loud sidechain compiles");
        if (!pLoud) { std::printf("err: %s\n", err.c_str()); return 1; }
        float outLoud = 0.0f;
        for (int b = 0; b < 20; ++b) {
            std::vector<float> c0(kBlock, loud), c1(kBlock, sig);
            outLoud = runOne(*pLoud, c0, c1);
        }

        std::printf("sidechain comp: quiet key out=%.4f, loud key out=%.4f\n",
                    outQuiet, outLoud);
        CHECK(outLoud < outQuiet * 0.8f, "loud sidechain key must suppress target");
        // Канал 1 без подавления: сигнал 0.25 проходит панораму (−3 дБ на ногу).
        CHECK(outQuiet > 0.1f, "quiet sidechain key must pass target");
    }

    // 2) Порядок исполнения: приёмник (канал 0) слушает ключ с канала 1.
    //    Компилятор обязан поставить канал 1 РАНЬШЕ канала 0.
    {
        EngineModel m;
        baseModel(m, 2);
        addScComp(m, /*ch=*/0, /*source=*/1, -20.0f);
        m.bumpRevision();

        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p != nullptr, "plan with reverse sidechain compiles");
        if (p) {
            int pos0 = -1, pos1 = -1;
            for (int i = 0; i < static_cast<int>(p->stripOrder.size()); ++i) {
                if (p->stripOrder[i] == 0) pos0 = i;
                if (p->stripOrder[i] == 1) pos1 = i;
            }
            std::printf("sidechain order: strip1@%d, strip0@%d\n", pos1, pos0);
            CHECK(pos1 >= 0 && pos0 >= 0 && pos1 < pos0,
                  "key source must run before consumer");
        }
    }

    // 3) Цикл сайдчейна (A слушает B, B слушает A) — компиляция отклоняется.
    {
        EngineModel m;
        baseModel(m, 2);
        addScComp(m, 0, 1, -20.0f);
        // Второй слот канала 1 слушает канал 0.
        auto& s1 = m.strips[1];
        auto& slot = s1.slots[0];
        slot.resetSidechain();
        slot.type = "comp";
        slot.valueCount.store(8);
        for (int q = 0; q < 8; ++q) slot.values[q].value.store(0.0f);
        s1.slotCount.store(1);
        slot.scEnabled.store(1);
        slot.scSource.store(0);
        slot.scDomain.store(kScDomainStrip);
        m.bumpRevision();

        auto p = compiler.compile(m, nullptr, &err);
        std::printf("sidechain cycle: compile=%s err=%s\n",
                    p ? "ok(?)" : "rejected", err.c_str());
        CHECK(p == nullptr, "sidechain cycle must be rejected");
    }

    // 4) Кросс-доменный источник (канал слушает «шину») не применяется:
    //    домен приёмника strip, а scDomain=bus → компилятор выключает ключ.
    {
        EngineModel m;
        baseModel(m, 2);
        m.strips[0].mainSend.store(0);
        auto& slot = m.strips[1].slots[0];
        slot.resetSidechain();
        slot.type = "comp";
        slot.valueCount.store(8);
        for (int q = 0; q < 8; ++q) slot.values[q].value.store(0.0f);
        slot.values[0].value.store(-20.0f);
        m.strips[1].slotCount.store(1);
        slot.scEnabled.store(1);
        slot.scSource.store(0);
        slot.scDomain.store(kScDomainBus);   // чужой домен
        m.bumpRevision();

        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p != nullptr, "cross-domain plan compiles (key dropped)");
        if (p) {
            CHECK(p->strips[1].chain[0].scBuf == nullptr,
                  "cross-domain sidechain must be dropped");
        }
    }

    if (failures == 0) std::printf("Sidechain: all tests passed\n");
    else std::printf("Sidechain: %d failures\n", failures);
    return failures ? 1 : 0;
}
