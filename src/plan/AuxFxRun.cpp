#include "plan/AuxFxRun.h"

#include "core/Dsp.h"
#include "plan/BusFxRun.h"

#include <algorithm>

namespace mixg::detail {
namespace {

BusFxCore core(AuxNodeState& a) {
    BusFxCore c;
    c.L           = a.auxL;
    c.R           = a.auxR;
    c.faderDb     = &a.faderDb;
    c.pan         = &a.pan;
    c.mute        = &a.mute;
    c.meterPeak   = &a.meterPeak;
    c.meterPeakDb = &a.meterPeakDb;
    c.meterPeakL  = &a.meterPeakL;
    c.meterPeakR  = &a.meterPeakR;
    c.clip        = &a.clip;
    c.curGain     = &a.curGain;
    c.curMute     = &a.curMute;
    c.curPanL     = &a.curPanL;
    c.curPanR     = &a.curPanR;
    c.pdc         = &a.pdc;
    return c;
}

BusFxCore core(FxNodeState& f) {
    BusFxCore c;
    c.L           = f.fxL;
    c.R           = f.fxR;
    c.faderDb     = &f.faderDb;
    c.pan         = &f.pan;
    c.mute        = &f.mute;
    c.meterPeak   = &f.meterPeak;
    c.meterPeakDb = &f.meterPeakDb;
    c.meterPeakL  = &f.meterPeakL;
    c.meterPeakR  = &f.meterPeakR;
    c.clip        = &f.clip;
    c.curGain     = &f.curGain;
    c.curMute     = &f.curMute;
    c.curPanL     = &f.curPanL;
    c.curPanR     = &f.curPanR;
    c.pdc         = &f.pdc;
    return c;
}

} // namespace

void runAux(AuxNodeState& a, float* masterL, float* masterR, int frames) noexcept {
    if (!a.auxL || !a.auxR) return;
    const PFrames n = static_cast<PFrames>(frames);

    runChain(a.chain, a.chainCount, a.auxL, a.auxR, n);

    const bool toMaster = a.toMaster.load(std::memory_order_relaxed) != 0;
    runBusCore(core(a), toMaster ? masterL : nullptr, toMaster ? masterR : nullptr,
               /*soloAttn=*/1.0f, frames);
}

void runFx(FxNodeState& f, float* masterL, float* masterR, float soloAttn,
           int frames) noexcept {
    if (!f.fxL || !f.fxR) return;
    const PFrames n = static_cast<PFrames>(frames);

    runChain(f.chain, f.chainCount, f.fxL, f.fxR, n);

    const bool toMaster = f.toMaster.load(std::memory_order_relaxed) != 0;
    runBusCore(core(f), toMaster ? masterL : nullptr, toMaster ? masterR : nullptr,
               soloAttn, frames);

    // Прямой сигнал FX-канала (обычно -200 дБ = выключен). Пишем после фейдера,
    // чтобы «FX-канал как параллельная шина» не зависел от wet-уровня.
    const float dryDb = f.dryDb.load(std::memory_order_relaxed);
    const float dryTarget = (dryDb <= kSilenceDb) ? 0.0f : dbToLin(dryDb);
    const float dDry = (dryTarget - f.curDry) / static_cast<float>(n);
    if (dryTarget > 0.0f || f.curDry > 0.0f) {
        float g = f.curDry;
        for (PFrames i = 0; i < n; ++i) {
            g += dDry;
            masterL[i] += f.fxL[i] * g;
            masterR[i] += f.fxR[i] * g;
        }
    }
    f.curDry = dryTarget;
}

void freeAux(AuxNodeState& a) noexcept {
    freeBusFx(a.auxL, a.auxR, a.pdc, a.chain, a.chainCount);
}

void freeFx(FxNodeState& f) noexcept {
    freeBusFx(f.fxL, f.fxR, f.pdc, f.chain, f.chainCount);
}

} // namespace mixg::detail
