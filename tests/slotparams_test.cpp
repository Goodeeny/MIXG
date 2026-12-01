// MIX.G — тест параметров слотов: значения из модели реально управляют DSP.
//
// Это контракт между control- и RT-стороной: модель хранит значения в
// user-единицах, компилятор передаёт их ядру, ядро меняет поведение.
// Без этого теста UI мог бы «рисовать ручки», которые ничего не делают.
#include "plan/KernelRegistry.h"
#include "plan/Model.h"
#include "plan/Plan.h"
#include "plan/PlanCompiler.h"

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using namespace mixg;

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); ++failures; } } while (0)

namespace {

constexpr int kBlock = 64;

void baseModel(EngineModel& m, const char* slotType) {
    m.sampleRate = 48000;
    m.period     = kBlock;
    m.stripCount.store(1);
    m.outCount.store(1);
    m.outs[0].physOutput.store(0);
    m.outs[0].enabled[0].store(1);

    auto& s = m.strips[0];
    s.active.store(1);
    s.physInput.store(0);
    s.pan.value.store(0.0f);
    s.faderDb.value.store(0.0f);
    s.mainSend.store(1);
    if (slotType) {
        s.slots[0].type = slotType;
        s.slots[0].bypass.store(0);
        s.slotCount.store(1);
    }
    m.bumpRevision();
}

// RMS последнего блока при синусе на входе.
float runSine(Plan& p, float amp, int blocks = 20) {
    std::vector<float> in(kBlock), out(kBlock);
    const float* ip[1] = { in.data() };
    float*       op[1] = { out.data() };
    double ph = 0.0;
    const double w = 2.0 * M_PI * 1000.0 / 48000.0;   // 1 кГц
    float last = 0.0f;
    for (int b = 0; b < blocks; ++b) {
        for (int i = 0; i < kBlock; ++i) {
            in[i] = amp * static_cast<float>(std::sin(ph));
            ph += w;
        }
        p.run(ip, 1, op, 1, kBlock);
        double acc = 0.0;
        for (float x : out) acc += static_cast<double>(x) * x;
        last = static_cast<float>(std::sqrt(acc / kBlock));
    }
    return last;
}

} // namespace

int main() {
    PlanCompiler compiler;
    std::string err;

    // 1) Слот EQ8 с усилением на 1 кГц поднимает уровень синуса.
    //    Ищем параметр GAIN по имени — тест не зависит от порядка параметров.
    {
        // 1 кГц попадает в полосу 2 (kDefaultFreqs[1]); ищем её gain и freq.
        const KernelDesc* kd = findNativeKernel("eq8");
        CHECK(kd != nullptr, "eq8 kernel exists");
        int gainIdx = -1, freqIdx = -1, typeIdx = -1, enabledIdx = -1;
        for (int i = 0; i < kd->n_params; ++i) {
            const std::string n = kd->params[i].name ? kd->params[i].name : "";
            if (n == "gain2") gainIdx = i;
            if (n == "freq2") freqIdx = i;
            if (n == "type2") typeIdx = i;
            if (n == "enabled2") enabledIdx = i;
        }
        CHECK(gainIdx >= 0 && freqIdx >= 0, "eq8 band 2 has gain/freq");

        EngineModel flat;
        baseModel(flat, "eq8");
        auto pFlat = compiler.compile(flat, nullptr, &err);
        CHECK(pFlat != nullptr, "compile flat eq8");
        const float flatRms = pFlat ? runSine(*pFlat, 0.2f) : 0.0f;

        EngineModel boosted;
        baseModel(boosted, "eq8");
        if (gainIdx >= 0) {
            auto& slot = boosted.strips[0].slots[0];
            // Полоса 2 — peak на 1 кГц (дефолтная частота), gain +12 дБ.
            slot.values[freqIdx].value.store(1000.0f);
            slot.values[gainIdx].value.store(12.0f);
            if (typeIdx >= 0) slot.values[typeIdx].value.store(0.0f);   // peak
            if (enabledIdx >= 0) slot.values[enabledIdx].value.store(1.0f);
            slot.valueCount.store(static_cast<uint8_t>(kMaxKernelParams < kd->n_params
                ? kMaxKernelParams : kd->n_params));
        }
        auto pBoost = compiler.compile(boosted, nullptr, &err);
        CHECK(pBoost != nullptr, "compile boosted eq8");
        const float boostRms = pBoost ? runSine(*pBoost, 0.2f) : 0.0f;

        CHECK(boostRms > flatRms * 1.5f,
              "eq8 gain parameter actually boosts the signal");
    }

    // 2) Bypass слота возвращает необработанный сигнал.
    {
        EngineModel m;
        baseModel(m, "comp");
        m.strips[0].slots[0].bypass.store(1);

        EngineModel ref;
        baseModel(ref, nullptr);

        auto pByp = compiler.compile(m, nullptr, &err);
        auto pRef = compiler.compile(ref, nullptr, &err);
        CHECK(pByp && pRef, "compile bypassed slot");
        if (pByp && pRef) {
            const float a = runSine(*pByp, 0.2f);
            const float b = runSine(*pRef, 0.2f);
            CHECK(std::fabs(a - b) < 1e-3f, "bypass is transparent");
        }
    }

    // 3) Неизвестное число параметров не ломает компиляцию.
    {
        EngineModel m;
        baseModel(m, "gate");
        m.strips[0].slots[0].valueCount.store(static_cast<uint8_t>(kMaxKernelParams));
        for (int i = 0; i < kMaxKernelParams; ++i)
            m.strips[0].slots[0].values[i].value.store(0.0f);
        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p != nullptr, "clamped param count compiles");
    }

    // 4) Пустой тип слота не создаёт узел цепочки.
    {
        EngineModel m;
        baseModel(m, nullptr);
        m.strips[0].slotCount.store(2);      // «дырки» без типа
        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p != nullptr, "compile with empty slot types");
        if (p) CHECK(p->strips[0].chainCount == 0, "empty slots produce no nodes");
    }

    if (failures == 0) std::printf("SlotParams: all tests passed\n");
    else std::printf("SlotParams: %d failures\n", failures);
    return failures ? 1 : 0;
}
