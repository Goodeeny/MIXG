#include "plan/BusRun.h"

#include "plan/BusFxRun.h"

namespace mixg::detail {

namespace {

BusFxCore core(BusNodeState& b) {
    BusFxCore c;
    c.L           = b.busL;
    c.R           = b.busR;
    c.faderDb     = &b.faderDb;
    c.mute        = &b.mute;
    c.meterPeak   = &b.meterPeak;
    c.meterPeakDb = &b.meterPeakDb;
    c.clip        = &b.clip;
    c.curGain     = &b.curGain;
    c.curMute     = &b.curMute;
    c.pdc         = &b.pdc;
    return c;
}

} // namespace

void runBus(BusNodeState& b, float* destL, float* destR,
            float soloAttn, int frames) noexcept {
    if (!b.busL || !b.busR) return;

    // Цепочка вставок шины — до фейдера и суммирования.
    runChain(b.chain, b.chainCount, b.busL, b.busR, static_cast<PFrames>(frames));

    const bool mainOn = b.mainOn.load(std::memory_order_relaxed);
    runBusCore(core(b), mainOn ? destL : nullptr, mainOn ? destR : nullptr,
               soloAttn, frames);
}

void freeBus(BusNodeState& b) noexcept {
    freeBusFx(b.busL, b.busR, b.pdc, b.chain, b.chainCount);
}

} // namespace mixg::detail
