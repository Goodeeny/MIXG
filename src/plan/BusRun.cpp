#include "plan/BusRun.h"

#include "core/Dsp.h"

#include <cstring>

namespace mixg::detail {

namespace {

inline void runChain(ChainNode* chain, int count, float* L, float* R, PFrames n) noexcept {
    for (int k = 0; k < count; ++k) {
        ChainNode& node = chain[k];
        if (!node.valid() || node.bypass) continue;
        ScParams sc{};
        node.desc->process(node.state, L, R, n, sc);
    }
}

} // namespace

void runBus(BusNodeState& b, float* masterL, float* masterR, int frames) noexcept {
    if (!b.busL || !b.busR) return;
    const PFrames n = static_cast<PFrames>(frames);

    runChain(b.chain, b.chainCount, b.busL, b.busR, n);

    // Fader с плавным переходом между блоками.
    const float target = dbToLin(b.faderDb);
    const float d = (target - b.curGain) / static_cast<float>(n);
    float g = b.curGain;
    for (PFrames i = 0; i < n; ++i) {
        g += d;
        b.busL[i] *= g;
        b.busR[i] *= g;
    }
    b.curGain = target;

    if (b.pdc.L.delay > 0) b.pdc.process(b.busL, b.busR, n);

    if (b.addToMaster) {
        mixNoGain(masterL, b.busL, n);
        mixNoGain(masterR, b.busR, n);
    }
}

void freeBus(BusNodeState& b) noexcept {
    delete[] b.busL; b.busL = nullptr;
    delete[] b.busR; b.busR = nullptr;

    delete[] b.pdc.L.buf; b.pdc.L.buf = nullptr;
    delete[] b.pdc.R.buf; b.pdc.R.buf = nullptr;

    for (int k = 0; k < b.chainCount; ++k) {
        if (b.chain[k].state) {
            ::operator delete(b.chain[k].state, std::align_val_t(16));
            b.chain[k].state = nullptr;
        }
        b.chain[k].desc = nullptr;
    }
    b.chainCount = 0;
}

} // namespace mixg::detail
