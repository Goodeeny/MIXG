#include "plan/BusRun.h"

#include "core/Dsp.h"
#include "plan/KernelRegistry.h"

#include <cstring>

namespace mixg::detail {

namespace {

inline void runChain(ChainNode* chain, int count, float* L, float* R, PFrames n) noexcept {
    for (int k = 0; k < count; ++k) {
        ChainNode& node = chain[k];
        if (!node.valid() || node.bypass.load(std::memory_order_relaxed)) continue;
        ScParams sc{};
        node.desc->process(node.state, L, R, n, sc);
    }
}

} // namespace

void runBus(BusNodeState& b, float* destL, float* destR,
            float soloAttn, int frames) noexcept {
    if (!b.busL || !b.busR) return;
    const PFrames n = static_cast<PFrames>(frames);

    runChain(b.chain, b.chainCount, b.busL, b.busR, n);

    // Fader + mute + solo: снимок параметров раз в блок, ramp по сэмплам.
    const float target = dbToLin(b.faderDb.load(std::memory_order_relaxed));
    const float mute   = (b.mute.load(std::memory_order_relaxed) ? 0.0f : 1.0f) * soloAttn;

    const float invN = 1.0f / static_cast<float>(n);
    const float d  = (target - b.curGain) * invN;
    const float dm = (mute   - b.curMute) * invN;
    float g  = b.curGain;
    float gm = b.curMute;
    for (PFrames i = 0; i < n; ++i) {
        g  += d;
        gm += dm;
        const float k = g * gm;
        b.busL[i] *= k;
        b.busR[i] *= k;
    }
    b.curGain = target;
    b.curMute = mute;

    // Метр шины — пик после фейдера.
    {
        float peak = peakOf(b.busL, n);
        const float pr = peakOf(b.busR, n);
        if (pr > peak) peak = pr;
        b.meterPeak.store(peak, std::memory_order_relaxed);
        b.meterPeakDb.store(peak > 1e-6f ? 20.0f * std::log10(peak) : -60.0f,
                            std::memory_order_relaxed);
        if (peak > 1.0f) b.clip.store(1, std::memory_order_relaxed);
    }

    if (b.pdc.L.delay > 0) b.pdc.process(b.busL, b.busR, n);

    if (destL && b.mainOn.load(std::memory_order_relaxed)) {
        mixNoGain(destL, b.busL, n);
        mixNoGain(destR, b.busR, n);
    }
}

void freeBus(BusNodeState& b) noexcept {
    delete[] b.busL; b.busL = nullptr;
    delete[] b.busR; b.busR = nullptr;

    delete[] b.pdc.L.buf; b.pdc.L.buf = nullptr;
    delete[] b.pdc.R.buf; b.pdc.R.buf = nullptr;

    for (int k = 0; k < b.chainCount; ++k) {
        freeKernelState(b.chain[k].desc, b.chain[k].state);
        b.chain[k].state = nullptr;
        b.chain[k].desc  = nullptr;
    }
    b.chainCount = 0;
}

} // namespace mixg::detail
