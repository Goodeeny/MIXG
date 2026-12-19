#include "plan/AuxFxRun.h"

#include "core/Dsp.h"
#include "plan/BusFxRun.h"
#include "plan/SendMix.h"

#include <algorithm>
#include <cstring>

namespace mixg::detail {
namespace {

BusFxCore core(AuxNodeState& a, std::atomic<uint32_t>* groupMask) {
    BusFxCore c;
    c.L           = a.auxL;
    c.R           = a.auxR;
    c.faderDb     = &a.faderDb;
    c.pan         = &a.pan;
    c.mute        = &a.mute;
    c.muteGroup   = &a.muteGroup;
    c.groupMask   = groupMask;
    c.meterPeak   = &a.meterPeak;
    c.meterPeakDb = &a.meterPeakDb;
    c.meterPeakL  = &a.meterPeakL;
    c.meterPeakR  = &a.meterPeakR;
    c.meterSmoothL = &a.meterSmoothL;
    c.meterSmoothR = &a.meterSmoothR;
    c.clip        = &a.clip;
    c.curGain     = &a.curGain;
    c.curMute     = &a.curMute;
    c.curPanL     = &a.curPanL;
    c.curPanR     = &a.curPanR;
    c.pdc         = &a.pdc;
    return c;
}

BusFxCore core(FxNodeState& f, std::atomic<uint32_t>* groupMask) {
    BusFxCore c;
    c.L           = f.fxL;
    c.R           = f.fxR;
    c.faderDb     = &f.faderDb;
    c.pan         = &f.pan;
    c.mute        = &f.mute;
    c.muteGroup   = &f.muteGroup;
    c.groupMask   = groupMask;
    c.meterPeak   = &f.meterPeak;
    c.meterPeakDb = &f.meterPeakDb;
    c.meterPeakL  = &f.meterPeakL;
    c.meterPeakR  = &f.meterPeakR;
    c.meterSmoothL = &f.meterSmoothL;
    c.meterSmoothR = &f.meterSmoothR;
    c.clip        = &f.clip;
    c.curGain     = &f.curGain;
    c.curMute     = &f.curMute;
    c.curPanL     = &f.curPanL;
    c.curPanR     = &f.curPanR;
    c.pdc         = &f.pdc;
    return c;
}

} // namespace

void runAux(AuxNodeState& a, float* masterL, float* masterR, int frames,
            bool feedFromMaster, std::atomic<uint32_t>* groupMask) noexcept {
    if (!a.auxL) return;
    const PFrames n = static_cast<PFrames>(frames);

    // Режим матрицы (postMaster): AUX питается сигналом мастера (он уже
    // посчитан — Plan::run зовёт такой AUX ПОСЛЕ мастера).
    // В мастер AUX не возвращается НИКОГДА — только на физвыход.
    if (feedFromMaster && masterL && masterR) {
        if (a.auxR) {
            mixNoGain(a.auxL, masterL, n);
            mixNoGain(a.auxR, masterR, n);
        } else {
            // моно-AUX: (L+R)/2
            for (PFrames i = 0; i < n; ++i) a.auxL[i] += 0.5f * (masterL[i] + masterR[i]);
        }
    }

    // ------------------------------------------------------------------
    // МОНО-AUX (auxR == nullptr): без панорамы, один буфер.
    // ------------------------------------------------------------------
    if (!a.auxR) {
        runChainMono(a.chain, a.chainCount, a.auxL, n);

        // Тап спектра после цепочки (моно).
        if (a.tapBuf && a.tapSlot.load(std::memory_order_relaxed) >= 0)
            std::memcpy(a.tapBuf, a.auxL, static_cast<size_t>(n) * sizeof(float));

        // Фейдер/mute/соло — тот же BusFxCore, но R не существует.
        // runBusCore требует c.R; отдаём тот же буфер и явно забираем только L
        // гейн, чтобы не применить его дважды.
        const float target = dbToLin(a.faderDb.load(std::memory_order_relaxed));
        bool muted = a.mute.load(std::memory_order_relaxed) != 0;
        if (!muted && groupMask) {
            const int g = a.muteGroup.load(std::memory_order_relaxed);
            if (g >= 0 && g < 32) {
                const uint32_t m = groupMask->load(std::memory_order_relaxed);
                if (m & (1u << g)) muted = true;
            }
        }
        const float mute   = muted ? 0.0f : 1.0f;
        const float invN   = 1.0f / static_cast<float>(n);
        const float dG     = (target - a.curGain) * invN;
        const float dM     = (mute   - a.curMute) * invN;
        float g = a.curGain, gm = a.curMute;
        for (PFrames i = 0; i < n; ++i) {
            g += dG; gm += dM;
            a.auxL[i] *= g * gm;
        }
        a.curGain = target;
        a.curMute = mute;

        // Метр (ballistics: атака мгновенно, спад ~20 дБ/с)
        {
            const float fall = 20.0f * static_cast<float>(n) / 48000.0f;
            const float peak = peakOf(a.auxL, n);
            const float db = peak > 1e-6f ? 20.0f * std::log10(peak) : -120.0f;
            float s = a.meterSmoothL;
            s = (db > s) ? db : std::max(-120.0f, s - fall);
            a.meterSmoothL = s;
            a.meterSmoothR = s;
            a.meterPeak.store(peak, std::memory_order_relaxed);
            a.meterPeakDb.store(s, std::memory_order_relaxed);
            a.meterPeakL.store(s, std::memory_order_relaxed);
            a.meterPeakR.store(s, std::memory_order_relaxed);
            if (peak > 1.0f) a.clip.store(1, std::memory_order_relaxed);
        }

        // В мастер AUX не возвращается: только физвыход (выходная матрица).
        return;
    }

    // ------------------------------------------------------------------
    // СТЕРЕО-AUX: pan — панорама СОБСТВЕННОГО монитора.
    // В мастер не возвращается: только физвыход (выходная матрица).
    // ------------------------------------------------------------------
    runChain(a.chain, a.chainCount, a.auxL, a.auxR, n);

    // Тап спектра после цепочки (стерео → моно-сумма).
    if (a.tapBuf && a.tapSlot.load(std::memory_order_relaxed) >= 0)
        for (PFrames i = 0; i < n; ++i) a.tapBuf[i] = 0.5f * (a.auxL[i] + a.auxR[i]);

    runBusCore(core(a, groupMask), nullptr, nullptr, /*soloAttn=*/1.0f, frames);
}

void runFx(FxNodeState& f, float* masterL, float* masterR, float soloAttn,
           int frames, const MixTargets* sends,
           std::atomic<uint32_t>* groupMask) noexcept {
    if (!f.fxL || !f.fxR) return;
    const PFrames n = static_cast<PFrames>(frames);

    runChain(f.chain, f.chainCount, f.fxL, f.fxR, n);

    // Тап спектра после цепочки (стерео → моно-сумма).
    if (f.tapBuf && f.tapSlot.load(std::memory_order_relaxed) >= 0)
        for (PFrames i = 0; i < n; ++i) f.tapBuf[i] = 0.5f * (f.fxL[i] + f.fxR[i]);

    const bool toMaster = f.toMaster.load(std::memory_order_relaxed) != 0;
    runBusCore(core(f, groupMask), toMaster ? masterL : nullptr, toMaster ? masterR : nullptr,
               soloAttn, frames);

    // Пост-фейдерные посылы FX в AUX (уровень из модели, ramp).
    if (sends) {
        for (int k = 0; k < f.sendCount; ++k) {
            const int bd = f.sendBus[k];
            const float tgt = dbToLin(f.sendDb[k].load(std::memory_order_relaxed));
            mixSendStereo(*sends, bd, f.fxL, f.fxR, n,
                          f.curSend[k], tgt,
                          &f.curSendPanL[k], &f.curSendPanR[k], f.curSendPanInit);
        }
    }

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
    delete[] a.tapBuf; a.tapBuf = nullptr;
}

void freeFx(FxNodeState& f) noexcept {
    freeBusFx(f.fxL, f.fxR, f.pdc, f.chain, f.chainCount);
    delete[] f.tapBuf; f.tapBuf = nullptr;
}

} // namespace mixg::detail
