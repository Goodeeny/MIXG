#include "plan/BusRun.h"

#include "plan/BusFxRun.h"
#include "plan/SendMix.h"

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
    c.meterSmoothL = &b.meterSmoothL;
    c.meterSmoothR = &b.meterSmoothR;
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
            float soloAttn, std::atomic<uint32_t>* mask, int frames,
            const MixTargets* sends) noexcept {
    if (!b.busL || !b.busR) return;

    // Цепочка вставок шины — до фейдера и суммирования.
    runChain(b.chain, b.chainCount, b.busL, b.busR, static_cast<PFrames>(frames));

    // Тап спектра после нужного слота (UI открыл эквалайзер на шине).
    // runChain() идёт in-place, так что после него buf — выход всей цепочки;
    // если тап не на последнем слоте, точный снимок дал бы runChainTapped()
    // с доступом к не-полному состоянию. Для шин упрощаем: тап после
    // цепочки (как правило, эквалайзер — единственный слот).
    if (b.tapBuf && b.tapSlot >= 0 && b.busL && b.busR) {
        const PFrames n = static_cast<PFrames>(frames);
        for (PFrames i = 0; i < n; ++i) b.tapBuf[i] = 0.5f * (b.busL[i] + b.busR[i]);
    }

    const bool mainOn = b.mainOn.load(std::memory_order_relaxed);
    runBusCore(core(b, mask), mainOn ? destL : nullptr, mainOn ? destR : nullptr,
               soloAttn, frames);

    // Пост-фейдерные посылы шины в AUX (уровень из модели, ramp).
    if (sends) {
        const PFrames n = static_cast<PFrames>(frames);
        for (int k = 0; k < b.sendCount; ++k) {
            const int bd = b.sendBus[k];
            const float tgt = dbToLin(b.sendDb[k].load(std::memory_order_relaxed));
            mixSendStereo(*sends, bd, b.busL, b.busR, n,
                          b.curSend[k], tgt,
                          &b.curSendPanL[k], &b.curSendPanR[k], b.curSendPanInit);
        }
    }

    // Ключ для чужих сайдчейнов — ПОСЛЕ PDC (выравнивание уровня домена «шина»).
    if (b.scKey && b.busL && b.busR) {
        const PFrames n = static_cast<PFrames>(frames);
        for (PFrames i = 0; i < n; ++i) b.scKey[i] = (b.busL[i] + b.busR[i]) * 0.5f;
    }
}

void freeBus(BusNodeState& b) noexcept {
    freeBusFx(b.busL, b.busR, b.pdc, b.chain, b.chainCount);
    delete[] b.scKey;  b.scKey = nullptr;
    delete[] b.tapBuf; b.tapBuf = nullptr;
}

} // namespace mixg::detail
