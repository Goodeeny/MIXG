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
    m.sampleRate = 48000; m.period = 64;
    m.stripCount.store(1); m.busCount.store(0); m.outCount.store(0);
    auto& s = m.strips[0];
    s.active.store(1); s.physInput.store(0); s.pan.value.store(0.0f);
    s.faderDb.value.store(0.0f); s.slotCount.store(0); s.mainSend.store(0);
    auto& slot = s.slots[0];
    slot.resetSidechain(); slot.type = "eq8"; slot.bypass.store(0);
    float v[64];
    const KernelDesc* kd = findNativeKernel("eq8");
    for (int i = 0; i < kd->n_params; ++i) v[i] = kd->params[i].def;
    v[eq8param::kGain] = 12.0f; v[eq8param::kQ] = 1.0f;
    for (int i = 0; i < kd->n_params; ++i) slot.values[i].value.store(v[i]);
    slot.valueCount.store((uint8_t)kd->n_params);
    s.slotCount.store(1);
    m.bumpRevision();

    PlanCompiler comp; std::string err;
    auto p = comp.compile(m, nullptr, &err);
    if (!p) { std::printf("compile err %s\n", err.c_str()); return 1; }

    StripNodeState& st = p->strips[0];
    std::printf("chainCount=%d tapSlot=%d tapBuf=%p\n", st.chainCount, st.tapSlot, (void*)st.tapBuf);
    st.tapSlot = 0;

    std::vector<float> in(64);
    const float* ip[1] = { in.data() };
    float prePeak = 0, tapPeak = 0, postPeak = 0;
    for (int b = 0; b < 40; ++b) {
        for (int i = 0; i < 64; ++i)
            in[i] = 0.1f * std::sin(2.0f * 3.14159265f * 60.0f * (b * 64 + i) / 48000.0f);
        p->run(ip, 1, nullptr, 0, 64);
        for (int i = 0; i < 64; ++i) {
            tapPeak = std::fmax(tapPeak, std::fabs(st.tapBuf[i]));
            prePeak = std::fmax(prePeak, std::fabs(st.preL[i]));
        }
    }
    std::printf("preL peak %.4f  tapBuf peak %.4f\n", prePeak, tapPeak);
}
