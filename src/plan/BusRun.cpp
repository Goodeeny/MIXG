#include "plan/BusRun.h"

#include "plan/BusFxRun.h"

namespace mixg::detail {

namespace {

BusFxCore core(BusNodeState& b, std::atomic<uint32_t>* mask) {
    BusFxCore c;
    c.L           = b.busL;
    c.R           = b.busR;
    c.faderDb     = &b.faderDb;
    c.pan         = &b.pan;
    c.mute        = &b.mute;
    c.muteGroup   = &b.muteGroup;
    c.groupMask   = mask;
    c.meterPeak   = &b.meterPeak;
    c.meterPeakDb = &b.meterPeakDb;
    c.meterPeakL  = &b.meterPeakL;
    c.meterPeakR  = &b.meterPeakR;
    c.clip        = &b.clip;
    c.curGain     = &b.curGain;
    c.curMute     = &b.curMute;
    c.curPanL     = &b.curPanL;
    c.curPanR     = &b.curPanR;
    c.pdc         = &b.pdc;
    return c;
}

} // namespace

void runBus(BusNodeState& b, float* destL, float* destR,
            float soloAttn, std::atomic<uint32_t>* mask, int frames) noexcept {
    if (!b.busL || !b.busR) return;

    // Цепочка вставок шины — до фейдера и суммирования.
    runChain(b.chain, b.chainCount, b.busL, b.busR, static_cast<PFrames>(frames));

    const bool mainOn = b.mainOn.load(std::memory_order_relaxed);
    runBusCore(core(b, mask), mainOn ? destL : nullptr, mainOn ? destR : nullptr,
               soloAttn, frames);
}

void freeBus(BusNodeState& b) noexcept {
    freeBusFx(b.busL, b.busR, b.pdc, b.chain, b.chainCount);
}

} // namespace mixg::detail
