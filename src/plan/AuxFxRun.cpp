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
    c.mute        = &a.mute;
    c.meterPeak   = &a.meterPeak;
    c.meterPeakDb = &a.meterPeakDb;
    c.clip        = &a.clip;
    c.curGain     = &a.curGain;
    c.curMute     = &a.curMute;
    c.pdc         = &a.pdc;
    return c;
}

BusFxCore core(FxNodeState& f) {
    BusFxCore c;
    c.L           = f.fxL;
    c.R           = f.fxR;
    c.faderDb     = &f.faderDb;
    c.mute        = &f.mute;
    c.meterPeak   = &f.meterPeak;
    c.meterPeakDb = &f.meterPeakDb;
    c.clip        = &f.clip;
    c.curGain     = &f.curGain;
    c.curMute     = &f.curMute;
    c.pdc         = &f.pdc;
    return c;
}

} // namespace

// Сглаженный баланс шины. Сигнал шины уже стерео (посылы панорамированы
// на каналах), поэтому это БАЛАНС, а не равномощный паннер: в центре
// (pan=0) оба канала остаются unity, иначе −3 дБ тише.
static void applyPan(float* L, float* R, float pan, float& cl, float& cr,
                     PFrames n) noexcept {
    const float tl = pan > 0.0f ? 1.0f - pan : 1.0f;   // право → левый глуше
    const float tr = pan < 0.0f ? 1.0f + pan : 1.0f;   // лево  → правый глуше
    const float dl = (tl - cl) / static_cast<float>(n);
    const float dr = (tr - cr) / static_cast<float>(n);
    float gl = cl, gr = cr;
    for (PFrames i = 0; i < n; ++i) {
        gl += dl; gr += dr;
        L[i] *= gl; R[i] *= gr;
    }
    cl = tl; cr = tr;
}

void runAux(AuxNodeState& a, float* masterL, float* masterR, int frames) noexcept {
    if (!a.auxL || !a.auxR) return;
    const PFrames n = static_cast<PFrames>(frames);

    runChain(a.chain, a.chainCount, a.auxL, a.auxR, n);
    applyPan(a.auxL, a.auxR, a.pan.load(std::memory_order_relaxed),
             a.curPanL, a.curPanR, n);

    const bool toMaster = a.toMaster.load(std::memory_order_relaxed) != 0;
    runBusCore(core(a), toMaster ? masterL : nullptr, toMaster ? masterR : nullptr,
               /*soloAttn=*/1.0f, frames);
}

void runFx(FxNodeState& f, float* masterL, float* masterR, int frames) noexcept {
    if (!f.fxL || !f.fxR) return;
    const PFrames n = static_cast<PFrames>(frames);

    runChain(f.chain, f.chainCount, f.fxL, f.fxR, n);
    applyPan(f.fxL, f.fxR, f.pan.load(std::memory_order_relaxed),
             f.curPanL, f.curPanR, n);

    const bool toMaster = f.toMaster.load(std::memory_order_relaxed) != 0;
    runBusCore(core(f), toMaster ? masterL : nullptr, toMaster ? masterR : nullptr,
               /*soloAttn=*/1.0f, frames);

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
