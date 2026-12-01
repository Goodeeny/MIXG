#include "plan/BusFxRun.h"

#include "core/Dsp.h"
#include "plan/KernelRegistry.h"

#include <cmath>

namespace mixg::detail {

void runChain(ChainNode* chain, int count, float* L, float* R, PFrames n) noexcept {
    for (int k = 0; k < count; ++k) {
        ChainNode& node = chain[k];
        if (!node.valid() || node.bypass.load(std::memory_order_relaxed)) continue;
        ScParams sc{};
        node.desc->process(node.state, L, R, n, sc);
    }
}

void runBusCore(const BusFxCore& c, float* destL, float* destR,
                float soloAttn, int frames) noexcept {
    if (!c.L || !c.R) return;
    const PFrames n = static_cast<PFrames>(frames);

    // Фейдер + mute + соло: снимок параметров раз в блок, ramp по сэмплам.
    const float target = dbToLin(c.faderDb->load(std::memory_order_relaxed));
    const float mute   = (c.mute->load(std::memory_order_relaxed) ? 0.0f : 1.0f) * soloAttn;

    const float invN = 1.0f / static_cast<float>(n);
    const float d  = (target - *c.curGain) * invN;
    const float dm = (mute   - *c.curMute) * invN;
    float g  = *c.curGain;
    float gm = *c.curMute;
    for (PFrames i = 0; i < n; ++i) {
        g  += d;
        gm += dm;
        const float k = g * gm;
        c.L[i] *= k;
        c.R[i] *= k;
    }
    *c.curGain = target;
    *c.curMute = mute;

    // Метр — пик после фейдера.
    {
        float peak = peakOf(c.L, n);
        const float pr = peakOf(c.R, n);
        if (pr > peak) peak = pr;
        c.meterPeak->store(peak, std::memory_order_relaxed);
        c.meterPeakDb->store(peak > 1e-6f ? 20.0f * std::log10(peak) : -60.0f,
                             std::memory_order_relaxed);
        if (peak > 1.0f) c.clip->store(1, std::memory_order_relaxed);
    }

    if (c.pdc->L.delay > 0) c.pdc->process(c.L, c.R, n);

    if (destL && destR) {
        mixNoGain(destL, c.L, n);
        mixNoGain(destR, c.R, n);
    }
}

void freeBusFx(float*& L, float*& R, StereoDelay& pdc,
               ChainNode* chain, int& chainCount) noexcept {
    delete[] L; L = nullptr;
    delete[] R; R = nullptr;
    delete[] pdc.L.buf; pdc.L.buf = nullptr;
    delete[] pdc.R.buf; pdc.R.buf = nullptr;

    for (int k = 0; k < chainCount; ++k) {
        freeKernelState(chain[k].desc, chain[k].state);
        chain[k].state = nullptr;
        chain[k].desc  = nullptr;
    }
    chainCount = 0;
}

} // namespace mixg::detail
