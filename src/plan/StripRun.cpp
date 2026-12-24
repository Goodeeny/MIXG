#include "plan/StripRun.h"

#include "core/Dsp.h"
#include "plan/BusFxRun.h"
#include "plan/KernelRegistry.h"

#include <cmath>
#include <cstring>

namespace mixg::detail {

namespace {

// Суммирование с рампом уровня посыла за блок (без щелчка).
inline void addRamped(float* dst, const float* src, PFrames n, float from, float to) noexcept {
    if (!dst || !src) return;
    if (from == to) {
        if (to != 0.0f) mixWithGain(dst, src, n, to);
        return;
    }
    const float step = (to - from) / static_cast<float>(n);
    float g = from;
    for (PFrames i = 0; i < n; ++i) {
        g += step;
        dst[i] += src[i] * g;
    }
}

// Сглаживание панорамы посыла в стерео-назначение — алгоритм Ardour
// (Panner1in2out): порог 0.002, интерполяция за ≤64 сэмпла, затем фиксация.
// Нужен отдельный от уровня: уровень может не меняться (from==to), но pan — да.
inline void addRampedPan(float* dstL, float* dstR, const float* src, PFrames n,
                         float from, float to,
                         float& curPanL, float& curPanR,
                         float tgtPanL, float tgtPanR) noexcept {
    if (!dstL || !dstR || !src) return;
    const PFrames limit = n < 64 ? n : 64;
    const bool panMove = std::fabs(tgtPanL - curPanL) > 0.002f ||
                         std::fabs(tgtPanR - curPanR) > 0.002f;
    const bool lvlMove = from != to;

    if (!panMove && !lvlMove) {
        const float g = to;
        if (g != 0.0f) {
            for (PFrames i = 0; i < n; ++i) {
                dstL[i] += src[i] * (g * curPanL);
                dstR[i] += src[i] * (g * curPanR);
            }
        }
        return;
    }

    const float stepL = lvlMove ? (to - from) / static_cast<float>(n) : 0.0f;
    const float spL = panMove ? (tgtPanL - curPanL) / static_cast<float>(limit) : 0.0f;
    const float spR = panMove ? (tgtPanR - curPanR) / static_cast<float>(limit) : 0.0f;
    float g = from, pL = curPanL, pR = curPanR;
    PFrames i = 0;
    for (; i < limit; ++i) {
        g += stepL; pL += spL; pR += spR;
        dstL[i] += src[i] * (g * pL);
        dstR[i] += src[i] * (g * pR);
    }
    if (panMove) {
        curPanL = tgtPanL; curPanR = tgtPanR;
        for (; i < n; ++i) {
            g += stepL;
            dstL[i] += src[i] * (g * tgtPanL);
            dstR[i] += src[i] * (g * tgtPanR);
        }
    } else {
        for (; i < n; ++i) {
            g += stepL;
            dstL[i] += src[i] * (g * curPanL);
            dstR[i] += src[i] * (g * curPanR);
        }
    }
}

// Тап для спектра после слота N — в моно-режиме (рабочий буфер mono).
inline void tapAfterSlotMono(StripNodeState& s, int slot, PFrames n) noexcept {
    if (!s.tapBuf || slot < 0 || s.tapSlot < 0) return;
    if (slot != s.tapSlot) return;
    std::memcpy(s.tapBuf, s.mono, static_cast<size_t>(n) * sizeof(float));
}

// Тап в стерео-режиме: моно-сумма, как у RTA.
inline void tapAfterSlotStereo(StripNodeState& s, int slot, PFrames n) noexcept {
    if (!s.tapBuf || slot < 0 || s.tapSlot < 0) return;
    if (slot != s.tapSlot) return;
    for (PFrames i = 0; i < n; ++i) s.tapBuf[i] = 0.5f * (s.preL[i] + s.preR[i]);
}

// Цепочка в моно + тап после нужного слота.
void chainMonoTapped(StripNodeState& s, PFrames n) noexcept {
    for (int k = 0; k < s.chainCount; ++k) {
        ChainNode& node = s.chain[k];
        if (!node.valid()) { tapAfterSlotMono(s, k, n); continue; }
        applyNodeLiveParams(node);
        if (node.bypass.load(std::memory_order_relaxed)) {
            tapAfterSlotMono(s, k, n);
            continue;
        }
        ScParams sc{};
        fillScParams(node, n, sc);

        if (node.desc->processMono) node.desc->processMono(node.state, s.mono, n, sc);
        else                        node.desc->process(node.state, s.mono, s.mono, n, sc);
        sanitizeBlock(s.mono, n);   // NaN/Inf/денормалы → 0 (страховка мика)

        if (node.desc->meter) {
            const int mn = node.desc->n_meters;
            const int upTo = mn < ChainNode::kMaxMeters ? mn : ChainNode::kMaxMeters;
            for (int m = 0; m < upTo; ++m)
                node.meterOut[m].store(node.desc->meter(node.state, m),
                                       std::memory_order_relaxed);
            node.meterCount.store(static_cast<uint8_t>(upTo), std::memory_order_relaxed);
        }
        tapAfterSlotMono(s, k, n);
    }
    if (s.chainCount == 0 && s.tapBuf && s.tapSlot >= 0) tapAfterSlotMono(s, 0, n);
}

} // namespace

void runChainTapped(StripNodeState& s, PFrames n) noexcept {
    for (int k = 0; k < s.chainCount; ++k) {
        ChainNode& node = s.chain[k];
        if (!node.valid()) { tapAfterSlotStereo(s, k, n); continue; }
        applyNodeLiveParams(node);
        if (node.bypass.load(std::memory_order_relaxed)) {
            tapAfterSlotStereo(s, k, n);
            continue;
        }
        ScParams sc{};
        fillScParams(node, n, sc);

        node.desc->process(node.state, s.preL, s.preR, n, sc);
        sanitizeBlock(s.preL, n);   // NaN/Inf/денормалы → 0 (страховка мика)
        if (s.preR != s.preL) sanitizeBlock(s.preR, n);
        if (node.desc->meter) {
            const int mn = node.desc->n_meters;
            const int upTo = mn < ChainNode::kMaxMeters ? mn : ChainNode::kMaxMeters;
            for (int m = 0; m < upTo; ++m)
                node.meterOut[m].store(node.desc->meter(node.state, m),
                                       std::memory_order_relaxed);
            node.meterCount.store(static_cast<uint8_t>(upTo), std::memory_order_relaxed);
        }
        tapAfterSlotStereo(s, k, n);
    }
    if (s.chainCount == 0 && s.tapBuf && s.tapSlot >= 0) tapAfterSlotStereo(s, 0, n);
}

// ---------------------------------------------------------------------------
// Один канал. Два пути.
//
// МОНО (stereo == 0, default):
//   вход → input gain/delay → [слоты] (processMono) → PDC → фейдер
//        → postMono  (БЕЗ панорамы; источник для всех отправок)
//
// СТЕРЕО (stereo == 1):
//   входL/R → input gain/delay → [слоты] (process) → PDC → фейдер
//        → postL/postR (уже стерео; в моно-назначение идёт (L+R)/2)
//
// ОТПРАВКИ:
//   мастер    — всегда стерео, применяется панорама КАНАЛА
//   стерео-AUX — панорама ПОСЫЛА (sendPan), панорама канала не участвует
//   моно-AUX   — без панорамы (ни канала, ни посыла)
//   сабгруппа  — стерео, но посыл в неё берёт панораму ПОСЫЛА (как AUX)
// ---------------------------------------------------------------------------
// Метр L/R (для стерео-канала): сохранение пиков в дБ с PPM-спадом 20 дБ/с.
void storeMeterLR(StripNodeState& s, float pL, float pR, PFrames n, unsigned rate) noexcept {
    const float dbl = pL > 1e-6f ? 20.0f * std::log10(pL) : -120.0f;
    const float dbr = pR > 1e-6f ? 20.0f * std::log10(pR) : -120.0f;
    const float decay = 20.0f * static_cast<float>(n) / static_cast<float>(rate > 0 ? rate : 48000);
    float sl = s.meterSmoothL; if (dbl > sl) sl = dbl; else sl -= decay; if (sl < -120.0f) sl = -120.0f;
    float sr = s.meterSmoothR; if (dbr > sr) sr = dbr; else sr -= decay; if (sr < -120.0f) sr = -120.0f;
    s.meterSmoothL = sl; s.meterSmoothR = sr;
    s.meterPeakL.store(sl, std::memory_order_relaxed);
    s.meterPeakR.store(sr, std::memory_order_relaxed);
}

void runStrip(StripNodeState& s,
              const float* input,
              const float* inputR,
              const MixTargets& t,
              int frames) noexcept {
    if (!input || !s.postL || !s.postR || !s.mono) return;
    const PFrames n = static_cast<PFrames>(frames);

    const bool stereo = s.stereo.load(std::memory_order_relaxed) != 0 && inputR != nullptr;

    const float inputDb = s.inputDb.load(std::memory_order_relaxed);
    const float inGain  = (inputDb != 0.0f) ? dbToLin(inputDb) : 1.0f;
    const float trimDb  = s.trimDb.load(std::memory_order_relaxed);

    // --- 1. Вход (gain + delay) ---------------------------------------
    if (!stereo) {
        if (inGain != 1.0f) {
            for (PFrames i = 0; i < n; ++i) s.mono[i] = input[i] * inGain;
        } else {
            std::memcpy(s.mono, input, static_cast<size_t>(n) * sizeof(float));
        }
        if (s.inputDelay.L.delay > 0) s.inputDelay.L.process(s.mono, s.mono, n);
    } else {
        if (inGain != 1.0f) {
            for (PFrames i = 0; i < n; ++i) {
                s.preL[i] = input[i] * inGain;
                s.preR[i] = inputR[i] * inGain;
            }
        } else {
            std::memcpy(s.preL, input,  static_cast<size_t>(n) * sizeof(float));
            std::memcpy(s.preR, inputR, static_cast<size_t>(n) * sizeof(float));
        }
        if (s.inputDelay.L.delay > 0) s.inputDelay.process(s.preL, s.preR, n);
    }

    // --- 2. Trim -------------------------------------------------------
    if (trimDb != 0.0f) {
        const float g = dbToLin(trimDb);
        if (!stereo) for (PFrames i = 0; i < n; ++i) s.mono[i] *= g;
        else         for (PFrames i = 0; i < n; ++i) { s.preL[i] *= g; s.preR[i] *= g; }
    }

    // --- 3. Цепочка ----------------------------------------------------
    if (!stereo) chainMonoTapped(s, n);
    else         runChainTapped(s, n);

    // --- 4. PDC --------------------------------------------------------
    if (!stereo) { if (s.pdc.L.delay > 0) s.pdc.L.process(s.mono, s.mono, n); }
    else         { if (s.pdc.L.delay > 0) s.pdc.process(s.preL, s.preR, n); }

    // --- 5. Ключ сайдчейна --------------------------------------------
    if (s.scKey) {
        if (!stereo) std::memcpy(s.scKey, s.mono, static_cast<size_t>(n) * sizeof(float));
        else for (PFrames i = 0; i < n; ++i) s.scKey[i] = (s.preL[i] + s.preR[i]) * 0.5f;
    }

    // --- 6. Фейдер + mute + solo --------------------------------------
    const float faderDb = s.faderDb.load(std::memory_order_relaxed);
    const float mute    = (s.mute.load(std::memory_order_relaxed) || t.groupMuted) ? 0.0f : 1.0f;
    const float g       = dbToLin(faderDb);
    const float muteTarget = mute * t.soloAttn;
    const float postMute   = (s.phase.load(std::memory_order_relaxed) ? -1.0f : 1.0f);

    // --- 7. Пре-фейдерные посылы (сигнал ДО фейдера) ------------------
    // В моно-канале сигнал = s.mono; в стерео — preL/preR.
    // Панорама: у моно-источника — панорама ПОСЫЛА, у стерео — сам стерео.
    for (int k = 0; k < s.sendCount; ++k) {
        if (!s.sendPre[k]) continue;
        const int b = s.sendBus[k];
        const float target = dbToLin(s.sendDb[k].load(std::memory_order_relaxed));
        if (!t.destL[b]) { s.curSend[k] = target; continue; }

        if (!stereo) {
            if (t.destMono[b]) {
                addRamped(t.destL[b], s.mono, n, s.curSend[k], target);
            } else {
                // Стерео-назначение: панорама ПОСЫЛА (Ardour pan-law + сглаживание).
                const float pan  = t.destPan[b];
                constexpr float kScale = -0.831783138f;
                const float pos = (pan + 1.0f) * 0.5f;
                auto law = [](float x) { return x * (kScale * x + 1.0f - kScale); };
                if (!s.curSendPanInit) { s.curSendPanL[k] = law(1.0f - pos); s.curSendPanR[k] = law(pos); }
                addRampedPan(t.destL[b], t.destR[b], s.mono, n,
                             s.curSend[k], target,
                             s.curSendPanL[k], s.curSendPanR[k],
                             law(1.0f - pos), law(pos));
            }
        } else {
            if (t.destMono[b]) {
                const float* r = t.destR[b];
                if (r) {
                    addRamped(t.destL[b], s.preL, n, s.curSend[k], target);
                    addRamped(t.destR[b], s.preR, n, s.curSend[k], target);
                } else {
                    // моно-назначение из стерео-источника: (L+R)/2
                    for (PFrames i = 0; i < n; ++i)
                        t.destL[b][i] += (s.preL[i] + s.preR[i]) * 0.5f * target;
                }
            } else {
                addRamped(t.destL[b], s.preL, n, s.curSend[k], target);
                addRamped(t.destR[b], s.preR, n, s.curSend[k], target);
            }
        }
        s.curSend[k] = target;
    }

    // --- 8. Фейдер → postMono / postL,R (БЕЗ панорамы для моно) -------
    // Снимок PRE для рекордера: до фейдера/мьюта/соло (сигнал после
    // trim+плагинов+PDC). Иначе фейдер мутирует буфер на месте.
    if (s.recPreMono || s.recPreL) {
        if (!stereo) {
            if (s.recPreMono) std::memcpy(s.recPreMono, s.mono, static_cast<size_t>(n) * sizeof(float));
        } else {
            if (s.recPreL) std::memcpy(s.recPreL, s.preL, static_cast<size_t>(n) * sizeof(float));
            if (s.recPreR) std::memcpy(s.recPreR, s.preR, static_cast<size_t>(n) * sizeof(float));
        }
    }
    const float invN = 1.0f / static_cast<float>(n);
    // --- Метр PRE-FADER (вход в канал до фейдера/мьюта): пик + PPM-спад ---
    // Источник сигнала — буферы до умножения на фейдер (mono / preL, preR).
    {
        const float pl = stereo ? peakOf(s.preL, n) : peakOf(s.mono, n);
        const float pr = stereo ? peakOf(s.preR, n) : pl;
        const float dbl = pl > 1e-6f ? 20.0f * std::log10(pl) : -120.0f;
        const float dbr = pr > 1e-6f ? 20.0f * std::log10(pr) : -120.0f;
        const float decay = 20.0f * static_cast<float>(n) / static_cast<float>(t.rate > 0 ? t.rate : 48000);
        float sl = s.meterPreSmoothL; if (dbl > sl) sl = dbl; else sl -= decay; if (sl < -120.0f) sl = -120.0f;
        float sr = s.meterPreSmoothR; if (dbr > sr) sr = dbr; else sr -= decay; if (sr < -120.0f) sr = -120.0f;
        s.meterPreSmoothL = sl; s.meterPreSmoothR = sr;
        s.meterPreL.store(sl, std::memory_order_relaxed);
        s.meterPreR.store(sr, std::memory_order_relaxed);
    }
    const float dG = (g - s.curGainL) * invN;
    const float dM = (muteTarget - s.curMute) * invN;
    if (!stereo) {
        float gm = s.curMute;
        float gain = s.curGainL;
        for (PFrames i = 0; i < n; ++i) {
            gain += dG; gm += dM;
            s.mono[i] *= gain * gm;
        }
        std::memcpy(s.postMono, s.mono, static_cast<size_t>(n) * sizeof(float));
        s.curGainL = g; s.curGainR = g; s.curMute = muteTarget;
    } else {
        float gl = s.curGainL, gr = s.curGainR, gm = s.curMute;
        for (PFrames i = 0; i < n; ++i) {
            gl += dG; gr += dG; gm += dM;
            s.preL[i] *= gl * gm;
            s.preR[i] *= gr * gm;
        }
        std::memcpy(s.postL, s.preL, static_cast<size_t>(n) * sizeof(float));
        std::memcpy(s.postR, s.preR, static_cast<size_t>(n) * sizeof(float));
        s.curGainL = g; s.curGainR = g; s.curMute = muteTarget;
    }

    // --- 9. (метр перенесён после панорамы — см. 10a) ----------------

// --- 10. Main: панорама КАНАЛА (мастер/шина всегда стерео) --------
    // Алгоритм Ardour (Panner1in2out): pan-law −3 dB + интерполяция ≤64
    // сэмплов + фиксация. pan-law: scale = 2 - 4*10^(-3/20) = -0.8318.
    // Центр (pan=0) даёт уровень −3 dB, а не 0 dB — как во всех консолях.
    if (t.mainL && s.mainOn.load(std::memory_order_relaxed)) {
        const float pan = s.pan.load(std::memory_order_relaxed);
        const PFrames limit = n < 64 ? n : 64;
        // Ardour pan-law: x в [0,1], coeff = x*(scale*x + 1 - scale)
        constexpr float kScale = -0.831783138f;
        const float panPos = (pan + 1.0f) * 0.5f;  // -1..+1 → 0..1
        const float panLpos = 1.0f - panPos;
        auto law = [](float x) { return x * (kScale * x + 1.0f - kScale); };
        float tgtL, tgtR;
        if (!stereo) {
            tgtL = law(panLpos) * postMute;
            tgtR = law(panPos) * postMute;
        } else {
            // Стерео-канал: balance (ослабляем противоположный).
            tgtL = ((pan > 0.0f) ? (1.0f - pan) : 1.0f) * postMute;
            tgtR = ((pan < 0.0f) ? (1.0f + pan) : 1.0f) * postMute;
        }

        const float* srcL = stereo ? s.postL : s.postMono;
        const float* srcR = stereo ? s.postR : s.postMono;

        float mPeakL = 0.0f, mPeakR = 0.0f;   // метр post-pan (реальный вклад в main)
        if (std::fabs(tgtL - s.curMainPanL) > 0.002f ||
            std::fabs(tgtR - s.curMainPanR) > 0.002f) {
            const float stepL = (tgtL - s.curMainPanL) / static_cast<float>(limit);
            const float stepR = (tgtR - s.curMainPanR) / static_cast<float>(limit);
            float pL = s.curMainPanL, pR = s.curMainPanR;
            PFrames i = 0;
            for (; i < limit; ++i) {
                pL += stepL; pR += stepR;
                t.mainL[i] += srcL[i] * pL;
                if (t.mainR) t.mainR[i] += srcR[i] * pR;
                const float al = std::fabs(srcL[i] * pL), ar = std::fabs(srcR[i] * pR);
                if (al > mPeakL) mPeakL = al; if (ar > mPeakR) mPeakR = ar;
            }
            for (; i < n; ++i) {
                t.mainL[i] += srcL[i] * tgtL;
                if (t.mainR) t.mainR[i] += srcR[i] * tgtR;
                const float al = std::fabs(srcL[i] * tgtL), ar = std::fabs(srcR[i] * tgtR);
                if (al > mPeakL) mPeakL = al; if (ar > mPeakR) mPeakR = ar;
            }
            s.curMainPanL = tgtL;
            s.curMainPanR = tgtR;
        } else {
            s.curMainPanL = tgtL;
            s.curMainPanR = tgtR;
            if (tgtL != 0.0f || tgtR != 0.0f) {
                for (PFrames i = 0; i < n; ++i) {
                    t.mainL[i] += srcL[i] * tgtL;
                    if (t.mainR) t.mainR[i] += srcR[i] * tgtR;
                    const float al = std::fabs(srcL[i] * tgtL), ar = std::fabs(srcR[i] * tgtR);
                    if (al > mPeakL) mPeakL = al; if (ar > mPeakR) mPeakR = ar;
                }
            }
        }

        // --- 10a. Метр канала: POST-PAN (реальный вклад в main, L+R max) ---
        // Так канал в центре показывает тот же уровень, что и мастер
        // (equal-power: L=R=0.707, peak=−3 дБ). Раньше метр был pre-pan и
        // расходился с мастером на −3 дБ.
        float peak = mPeakL > mPeakR ? mPeakL : mPeakR;
        const float peakDb = peak > 1e-6f ? 20.0f * std::log10(peak) : -120.0f;
        float smDb = s.meterSmooth;
        if (peakDb > smDb) smDb = peakDb;
        else smDb -= 20.0f * static_cast<float>(n) / static_cast<float>(t.rate > 0 ? t.rate : 48000);
        if (smDb < -120.0f) smDb = -120.0f;
        s.meterSmooth = smDb;
        s.meterPeak.store(peak, std::memory_order_relaxed);
        s.meterPeakDb.store(smDb, std::memory_order_relaxed);
        storeMeterLR(s, mPeakL, mPeakR, n, t.rate);
        if (peak > 1.0f) s.clip.store(1, std::memory_order_relaxed);
    } else {
        // main выключен (канал только в посылы) — метр post-fader.
        const float* pkL = stereo ? s.postL : s.postMono;
        const float* pkR = stereo ? s.postR : s.postMono;
        float pL = peakOf(pkL, n);
        float pR = stereo ? peakOf(pkR, n) : pL;
        float peak = pL > pR ? pL : pR;
        peak *= std::fabs(postMute);
        const float peakDb = peak > 1e-6f ? 20.0f * std::log10(peak) : -120.0f;
        float smDb = s.meterSmooth;
        if (peakDb > smDb) smDb = peakDb;
        else smDb -= 20.0f * static_cast<float>(n) / static_cast<float>(t.rate > 0 ? t.rate : 48000);
        if (smDb < -120.0f) smDb = -120.0f;
        s.meterSmooth = smDb;
        s.meterPeak.store(peak, std::memory_order_relaxed);
        s.meterPeakDb.store(smDb, std::memory_order_relaxed);
        const float mute = std::fabs(postMute);
        storeMeterLR(s, pL * mute, pR * mute, n, t.rate);
        if (peak > 1.0f) s.clip.store(1, std::memory_order_relaxed);
    }

    // --- 11. Пост-фейдерные посылы ------------------------------------
    for (int k = 0; k < s.sendCount; ++k) {
        if (s.sendPre[k]) continue;
        const int b = s.sendBus[k];
        const float target = dbToLin(s.sendDb[k].load(std::memory_order_relaxed));
        if (!t.destL[b]) { s.curSend[k] = target; continue; }

        if (!stereo) {
            if (t.destMono[b]) {
                addRamped(t.destL[b], s.postMono, n, s.curSend[k], target);
            } else {
                const float pan = t.destPan[b];
                constexpr float kScale = -0.831783138f;
                const float pos = (pan + 1.0f) * 0.5f;
                auto law = [](float x) { return x * (kScale * x + 1.0f - kScale); };
                if (!s.curSendPanInit) { s.curSendPanL[k] = law(1.0f - pos); s.curSendPanR[k] = law(pos); }
                addRampedPan(t.destL[b], t.destR[b], s.postMono, n,
                             s.curSend[k], target,
                             s.curSendPanL[k], s.curSendPanR[k],
                             law(1.0f - pos), law(pos));
            }
        } else {
            if (t.destMono[b]) {
                if (t.destR[b]) {
                    addRamped(t.destL[b], s.postL, n, s.curSend[k], target);
                    addRamped(t.destR[b], s.postR, n, s.curSend[k], target);
                } else {
                    for (PFrames i = 0; i < n; ++i)
                        t.destL[b][i] += (s.postL[i] + s.postR[i]) * 0.5f * target;
                }
            } else {
                addRamped(t.destL[b], s.postL, n, s.curSend[k], target);
                addRamped(t.destR[b], s.postR, n, s.curSend[k], target);
            }
        }
        s.curSend[k] = target;
    }

    s.curSendPanInit = true;
}

void freeStrip(StripNodeState& s) noexcept {
    delete[] s.mono;     s.mono = nullptr;
    delete[] s.postMono; s.postMono = nullptr;
    delete[] s.preL;   s.preL = nullptr;
    delete[] s.preR;   s.preR = nullptr;
    delete[] s.postL;  s.postL = nullptr;
    delete[] s.postR;  s.postR = nullptr;
    delete[] s.recPreL;    s.recPreL = nullptr;
    delete[] s.recPreR;    s.recPreR = nullptr;
    delete[] s.recPreMono; s.recPreMono = nullptr;
    delete[] s.scKey;  s.scKey = nullptr;
    delete[] s.tapBuf; s.tapBuf = nullptr;

    delete[] s.inputDelay.L.buf; s.inputDelay.L.buf = nullptr;
    delete[] s.inputDelay.R.buf; s.inputDelay.R.buf = nullptr;
    delete[] s.pdc.L.buf;        s.pdc.L.buf = nullptr;
    delete[] s.pdc.R.buf;        s.pdc.R.buf = nullptr;

    for (int k = 0; k < s.chainCount; ++k) {
        freeKernelState(s.chain[k].desc, s.chain[k].state);
        s.chain[k].state = nullptr;
        s.chain[k].desc  = nullptr;
    }
    s.chainCount = 0;
}

} // namespace mixg::detail
