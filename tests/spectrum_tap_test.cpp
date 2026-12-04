// MIX.G — тап спектра: спектр должен описывать сигнал ПОСЛЕ выбранного слота.
//
// Проверяем в план-уровне (без LSP/FFT):
//   1) при tapSlot = N буфер канала содержит выход слота N, а не вход;
//   2) тап на канале 2 не затрагивает канал 1;
//   3) tapSlot = -1 — копирования нет.
//
// FFT здесь ни при чём: важно, что в tapBuf лежит именно тот сигнал,
// который UI потом анализирует.
#include "plan/Plan.h"
#include "plan/PlanCompiler.h"
#include "plan/KernelRegistry.h"
#include "dsp/EQ8.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace mixg;
using namespace mixg::dsp;

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("FAIL: %s\n", msg); ++failures; } } while (0)

namespace {

constexpr int kBlock = 64;

void baseModel(EngineModel& m, int strips) {
    m.sampleRate = 48000;
    m.period     = kBlock;
    m.stripCount.store(strips);
    m.busCount.store(0);
    m.outCount.store(0);
    for (int i = 0; i < strips; ++i) {
        auto& s = m.strips[static_cast<size_t>(i)];
        s.active.store(1);
        s.physInput.store(i);
        s.pan.value.store(0.0f);
        s.faderDb.value.store(0.0f);
        s.slotCount.store(0);
        s.mainSend.store(0);      // в мастер не идёт — важен только tap
    }
}

// EQ8 с ярким бустом полосы, чтобы выход слота отличался от входа.
void addBoostEq(EngineModel& m, int ch) {
    auto& s = m.strips[static_cast<size_t>(ch)];
    auto& slot = s.slots[0];
    slot.resetSidechain();
    slot.type = "eq8";
    slot.bypass.store(0);
    const int nv = eq8param::kNumParams;
    // Дефолты ядра, затем поднимаем полосу 1 (60 Гц) на +12 дБ, Q = 1.
    float v[64];
    const KernelDesc* kd = findNativeKernel("eq8");
    for (int i = 0; i < nv; ++i) v[i] = kd ? kd->params[i].def : 0.0f;
    v[eq8param::kGain] = 12.0f;
    v[eq8param::kQ]    = 1.0f;
    for (int i = 0; i < nv; ++i) slot.values[i].value.store(v[i]);
    slot.valueCount.store(static_cast<uint8_t>(nv));
    s.slotCount.store(1);
}

float peak(const float* p, int n) {
    float m = 0.0f;
    for (int i = 0; i < n; ++i) m = std::fmax(m, std::fabs(p[i]));
    return m;
}

} // namespace

int main() {
    PlanCompiler compiler;
    std::string err;

    // 1) Тап после слота 0 даёт выход EQ, а не вход.
    {
        EngineModel m;
        baseModel(m, 1);
        addBoostEq(m, 0);
        m.bumpRevision();

        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p != nullptr, "plan with EQ compiles");
        if (!p) { std::printf("err %s\n", err.c_str()); return 1; }

        StripNodeState& s = p->strips[0];
        CHECK(s.tapBuf != nullptr, "strip has tap buffer");
        CHECK(s.tapSlot == -1, "tap off by default");

        // Вход — синус 60 Гц (в полосе буста), амплитуда 0.1.
        // Фаза должна быть НЕПРЕРЫВНОЙ между блоками: при сбросе на каждом
        // блоке получаются разрывы (щелчки), и фильтр работает по другому
        // сигналу — тест тогда меряет не то, что слышит.
        std::vector<float> in(kBlock);
        const double twoPi = 2.0 * 3.14159265358979;
        auto fillSine = [&](int block) {
            for (int i = 0; i < kBlock; ++i) {
                const double t = double(block) * kBlock + i;
                in[i] = 0.1f * std::sin(twoPi * 60.0 * t / 48000.0);
            }
        };

        // Без тапа буфер не обновляется.
        const float* ip[1] = { in.data() };
        for (int b = 0; b < 30; ++b) { fillSine(b); p->run(ip, 1, nullptr, 0, kBlock); }
        CHECK(peak(s.tapBuf, kBlock) == 0.0f, "tap off → no copy");

        // Включаем тап после слота 0.
        s.tapSlot = 0;
        float tapAt = 0.0f;
        for (int b = 30; b < 70; ++b) {
            fillSine(b);
            p->run(ip, 1, nullptr, 0, kBlock);
            tapAt = peak(s.tapBuf, kBlock);
        }
        std::printf("tap ch0 after EQ: %.4f (input after pan ≈ %.4f)\n", tapAt, 0.0707f);
        // Вход 0.1 после панорамы −3 дБ ≈ 0.0707; буст +12 дБ на 60 Гц →
        // выход в этой полосе заметно выше. Проверяем именно «выше входа»,
        // а не абсолютное значение (оно зависит от фазы на 64-кадровом блоке).
        CHECK(tapAt > 0.09f, "tap sees POST-EQ signal (above attenuated input)");
    }

    // 2) Тап на канале 1 не трогает канал 0.
    {
        EngineModel m;
        baseModel(m, 2);
        m.bumpRevision();

        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p != nullptr, "2-strip plan compiles");
        if (!p) return 1;

        p->strips[1].tapSlot = 0;

        std::vector<float> in(kBlock, 0.25f);
        const float* ip[2] = { in.data(), in.data() };
        for (int b = 0; b < 10; ++b) p->run(ip, 2, nullptr, 0, kBlock);

        CHECK(peak(p->strips[1].tapBuf, kBlock) > 0.05f, "tap of ch1 is filled");
        CHECK(peak(p->strips[0].tapBuf, kBlock) == 0.0f, "ch0 tap untouched");
    }

    // 3) tapSlot вне цепочки (нет слота) — ничего не копируется.
    {
        EngineModel m;
        baseModel(m, 1);
        m.bumpRevision();
        auto p = compiler.compile(m, nullptr, &err);
        if (!p) return 1;

        p->strips[0].tapSlot = 3;   // нет такого слота
        std::vector<float> in(kBlock, 0.25f);
        const float* ip[1] = { in.data() };
        for (int b = 0; b < 10; ++b) p->run(ip, 1, nullptr, 0, kBlock);
        CHECK(peak(p->strips[0].tapBuf, kBlock) == 0.0f,
              "tap for missing slot must not copy");
    }

    if (failures == 0) std::printf("Spectrum tap: all tests passed\n");
    else std::printf("Spectrum tap: %d failures\n", failures);
    return failures ? 1 : 0;
}
