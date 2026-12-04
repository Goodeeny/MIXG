// Верификация источника звука через ALSA loopback невозможна (карта занята).
// Используем другой путь: подаём сигнал прямо в план и пишем выход в WAV,
// затем ищем broadband-щелчки (резкие выбросы производной).
#include "plan/Plan.h"
#include "plan/PlanCompiler.h"
#include "plan/KernelRegistry.h"
#include "dsp/EQ8.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace mixg;
using namespace mixg::dsp;

int main() {
    EngineModel m;
    m.sampleRate = 48000;
    m.period = 64;
    m.stripCount.store(1);
    m.busCount.store(0);
    m.outCount.store(1);

    auto& s = m.strips[0];
    s.active.store(1);
    s.physInput.store(0);
    s.pan.value.store(0.0f);
    s.faderDb.value.store(0.0f);
    s.mainSend.store(1);

    auto& slot = s.slots[0];
    slot.resetSidechain();
    slot.type = "eq8";
    slot.bypass.store(0);
    const KernelDesc* kd = findNativeKernel("eq8");
    float v[64];
    for (int i = 0; i < kd->n_params; ++i) v[i] = kd->params[i].def;
    for (int i = 0; i < kd->n_params; ++i) slot.values[i].value.store(v[i]);
    slot.valueCount.store(static_cast<uint8_t>(kd->n_params));
    s.slotCount.store(1);

    m.outs[0].physOutput.store(0);
    m.outs[0].enabled[0].store(1);
    m.bumpRevision();

    PlanCompiler comp;
    std::string err;
    auto p = comp.compile(m, nullptr, &err);
    if (!p) { std::printf("compile err: %s\n", err.c_str()); return 1; }

    const int N = 64;
    std::vector<float> in(N);
    const float* ip[1] = { in.data() };
    std::vector<float> out(N);
    float* op[1] = { out.data() };

    double ph = 0.0;
    double maxJump = 0.0;
    long long jumps = 0;

    // Смена gain во время работы (как ручкой): каждые 50 блоков.
    for (int blk = 0; blk < 2000; ++blk) {
        if (blk % 50 == 0) {
            const float g = ((blk / 50) % 2) ? 9.0f : 0.0f;
            // Fast-path: меняем значение в модели и применяем БЕЗ пересборки.
            m.strips[0].slots[0].values[3 * 6 + eq8param::kGain].value.store(g);
            ChainNode& node = p->strips[0].chain[0];
            float vv[64];
            for (int i = 0; i < kd->n_params; ++i)
                vv[i] = m.strips[0].slots[0].values[i].value.load();
            kd->set(node.state, vv, false);
        }
        for (int i = 0; i < N; ++i) {
            in[i] = (float)(0.3 * std::sin(ph));
            ph += 2 * M_PI * 1000.0 / 48000.0;
        }
        p->run(ip, 1, op, 1, N);

        for (int i = 1; i < N; ++i) {
            const double d = std::fabs((double)out[i] - (double)out[i - 1]);
            if (blk > 10 && d > maxJump) maxJump = d;
            if (blk > 10 && d > 0.5) ++jumps;
        }
    }
    std::printf("max sample delta = %.4f (норма 1 кГц/0.3*4 = ~0.157), резких (>0.5): %lld\n",
                maxJump, jumps);
    std::printf("%s\n", jumps == 0 ? "ЩЕЛЧКОВ НЕТ" : "ЕСТЬ ЩЕЛЧКИ");
    return 0;
}
