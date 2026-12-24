#include "plan/Plan.h"

#include "core/Dsp.h"
#include "plan/AuxFxRun.h"
#include "plan/BusRun.h"
#include "plan/BusFxRun.h"
#include "plan/PlanMatrix.h"
#include "plan/PlanRouting.h"
#include "plan/StripRun.h"
#include "plan/Solo.h"
#include "plan/KernelRegistry.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace mixg {
namespace {

// Плавный множитель громкости: подтягиваем к цели без скачков.
inline float ramp(float cur, float target, float step) noexcept {
    if (cur < target) return std::min(cur + step, target);
    if (cur > target) return std::max(cur - step, target);
    return target;
}

} // namespace

int Plan::run(const float* const* in, int numIn,
              float* const* out, int numOut,
              int frames) noexcept {
    if (!masterL || !masterR || frames <= 0 || frames > maxFrames) return 0;
    const PFrames n = static_cast<PFrames>(frames);

    // Экстренный mute: тишина без обработки.
    if (master.emergencyMute.load(std::memory_order_relaxed)) {
        for (int c = 0; c < numOut; ++c) if (out[c]) zero(out[c], n);
        return frames;
    }

    for (int c = 0; c < numOut; ++c) if (out[c]) zero(out[c], n);
    zero(masterL, n);
    zero(masterR, n);

    for (auto& bus : buses) {
        if (bus.busL) zero(bus.busL, n);
        if (bus.busR) zero(bus.busR, n);
    }
    for (auto& a : auxes) {
        if (a.auxL) zero(a.auxL, n);
        if (a.auxR) zero(a.auxR, n);
    }
    for (auto& f : fx) {
        if (f.fxL) zero(f.fxL, n);
        if (f.fxR) zero(f.fxR, n);
    }

    // Снимок соло-состояния: два атомика на блок.
    const int   soloCount  = master.soloCount.load(std::memory_order_relaxed);
    const float soloMuteDb = master.soloMuteDb.load(std::memory_order_relaxed);

    // Стрипы.
    //
    // Если устройства держит потеря (numIn == 0 или вход не назначен), стрип
    // всё равно прогоняется с нулевым входом. Иначе плагин не получает
    // process() и его параметры «зависают»: UI двигает ручку, звук не меняется,
    // а после возврата устройства он применился бы с опозданием.
    static const float kSilence[kMaxBlock]{};
    for (const int id : stripOrder) {
        StripNodeState& s = strips[static_cast<size_t>(id)];
        const float* src = (s.physInput >= 0 && s.physInput < numIn) ? in[s.physInput] : nullptr;
        // Второй вход — только в стерео-режиме и если назначен.
        const float* srcR = nullptr;
        if (s.stereo.load(std::memory_order_relaxed) &&
            s.physInputR >= 0 && s.physInputR < numIn) {
            srcR = in[s.physInputR];
        }
        if (!src) src = kSilence;
        detail::runStrip(s, src, srcR,
                         detail::stripTargets(*this, id, soloCount, soloMuteDb), frames);
    }

    // Шины — в топологическом порядке (дети раньше родителей).
    // Обрабатываем ВСЕ шины (и тап спектра для них), даже если шина не
    // выведена в мастер (mainOn=false): вывод в мастер/другую шину внутри
    // runBus управляется тем же флагом. Иначе RTA шины, не идущей в мастер,
    // был бы пустым.
    for (const int id : busOrder) {
        BusNodeState& b = buses[static_cast<size_t>(id)];
        float* destL = nullptr;
        float* destR = nullptr;
        detail::busDestination(*this, id, &destL, &destR);
        const MixTargets bt = detail::busSendTargets(*this, id);
        detail::runBus(b, destL, destR,
                       busSoloAttenuation(b, soloCount, soloMuteDb),
                       &master.muteGroupMask, frames, &bt);
    }

    // AUX (мониторы) и FX (эффекты) — после сабгрупп: они не питают их.
    // FX может посылать в AUX, поэтому FX идут ДО AUX: их посылы успевают
    // накопиться в буферах AUX, которые обрабатываются в runAux следом.
    for (int i = 0; i < static_cast<int>(fx.size()); ++i) {
        FxNodeState& fn = fx[static_cast<size_t>(i)];
        const MixTargets ft = detail::fxSendTargets(*this, i);
        detail::runFx(fn, masterL, masterR,
                      soloAttenuation(fn.solo.load(std::memory_order_relaxed) != 0,
                                      soloCount, soloMuteDb), frames, &ft,
                      &master.muteGroupMask);
    }
    // Обычные AUX (не «режим матрицы») — до мастера; FX идут раньше, чтобы
    // их посылы успели накопиться в AUX-буферах.
    for (auto& a : auxes) {
        if (a.postMaster.load(std::memory_order_relaxed) == 0)
            detail::runAux(a, masterL, masterR, frames, /*feedFromMaster=*/false,
                           &master.muteGroupMask);
    }

    // Точки съёма мастера для «режима матрицы» AUX (matrixSrc):
    //   0 — post-fader (сам masterL/R — отдельный буфер не нужен),
    //   1 — pre-fader (после мастер-цепи, до gain/pan/limiter),
    //   2 — master input (до цепи вставок мастера — «вход мастера»).
    // Набор нужных точек сканируем раз в блок (RT-safe, только атомики).
    bool needTap[Plan::kMaxMatrixTap] = {};
    bool tapFilled[Plan::kMaxMatrixTap] = {};
    for (auto& a : auxes) {
        if (a.postMaster.load(std::memory_order_relaxed) == 0) continue;
        const unsigned t = a.matrixSrc.load(std::memory_order_relaxed);
        if (t >= 1 && t < static_cast<unsigned>(Plan::kMaxMatrixTap)) needTap[t] = true;
    }
    for (int t = 1; t < Plan::kMaxMatrixTap; ++t) {
        if (needTap[t] && !masterTapL[t]) needTap[t] = false;   // нет буфера — fallback
    }

    // Тап «вход мастера» (2) — до цепи вставок мастера.
    if (needTap[2] && masterTapL[2] && masterTapR[2]) {
        std::memcpy(masterTapL[2], masterL, static_cast<size_t>(n) * sizeof(float));
        std::memcpy(masterTapR[2], masterR, static_cast<size_t>(n) * sizeof(float));
        tapFilled[2] = true;
    }

    // Мастер: сначала цепочка вставок (EQ/комп/гейт мастера), затем gain,
    // панорама и клип. Параметры читаются один раз на блок.
    for (int k = 0; k < master.chainCount; ++k)
        detail::runChainNode(master.chain[k], masterL, masterR, static_cast<PFrames>(n));

    // Тап «pre fader» (1) — после всей цепочки, до gain/pan/limiter.
    if (needTap[1] && masterTapL[1] && masterTapR[1]) {
        std::memcpy(masterTapL[1], masterL, static_cast<size_t>(n) * sizeof(float));
        std::memcpy(masterTapR[1], masterR, static_cast<size_t>(n) * sizeof(float));
        tapFilled[1] = true;
    }

    const float gainTarget = dbToLin(master.gainDb.load(std::memory_order_relaxed));
    const float panM       = master.pan.load(std::memory_order_relaxed);
    const float panLT      = panM > 0.0f ? 1.0f - panM : 1.0f;
    const float panRT      = panM < 0.0f ? 1.0f + panM : 1.0f;
    const float thrDb      = master.limiterThresh.load(std::memory_order_relaxed);
    const float limTarget  = (thrDb > 0.0f) ? std::min(1.0f, dbToLin(thrDb)) : 1.0f;

    const float gStep = (gainTarget - master.curGain) / static_cast<float>(n);
    const float lStep = (limTarget  - master.curLim)  / static_cast<float>(n);
    const float pLStep = (panLT - master.curPanL) / static_cast<float>(n);
    const float pRStep = (panRT - master.curPanR) / static_cast<float>(n);

    float g   = master.curGain;
    float lim = master.curLim;
    float mpl = master.curPanL;
    float mpr = master.curPanR;
    for (PFrames i = 0; i < n; ++i) {
        g   += gStep;
        lim += lStep;
        mpl += pLStep;
        mpr += pRStep;
        float l = masterL[i] * g * mpl;
        float r = masterR[i] * g * mpr;
        if (!std::isfinite(l)) l = 0.0f;
        if (!std::isfinite(r)) r = 0.0f;
        l = std::clamp(l, -lim, lim);
        r = std::clamp(r, -lim, lim);
        masterL[i] = l;
        masterR[i] = r;
    }
    master.curGain = gainTarget;
    master.curLim  = limTarget;
    master.curPanL = panLT;
    master.curPanR = panRT;

    // Метр мастера: sample-peak + ballistics (PPM 20 дБ/с) + клип.
    {
        const int rate = sampleRate > 0 ? sampleRate : 48000;
        const float fall = 20.0f * static_cast<float>(n) / static_cast<float>(rate);
        const float peakL = peakOf(masterL, n);
        const float peakR = peakOf(masterR, n);
        // ballistics L/R (атака мгновенно, спад 20 дБ/с)
        const float dbL = peakL > 1e-6f ? 20.0f * std::log10(peakL) : -120.0f;
        const float dbR = peakR > 1e-6f ? 20.0f * std::log10(peakR) : -120.0f;
        master.masterSmoothL = (dbL > master.masterSmoothL) ? dbL : std::max(-120.0f, master.masterSmoothL - fall);
        master.masterSmoothR = (dbR > master.masterSmoothR) ? dbR : std::max(-120.0f, master.masterSmoothR - fall);
        master.masterPeakL.store(master.masterSmoothL, std::memory_order_relaxed);
        master.masterPeakR.store(master.masterSmoothR, std::memory_order_relaxed);
        const float peak = peakL > peakR ? peakL : peakR;
        master.masterPeak.store(peak, std::memory_order_relaxed);
        master.masterPeakDb.store(std::max(master.masterSmoothL, master.masterSmoothR),
                                  std::memory_order_relaxed);
        if (peak > 1.0f) master.masterClip.store(1, std::memory_order_relaxed);
    }

    // AUX в «режиме матрицы» (postMaster): питаются сигналом мастера
    // (точка съёма — matrixSrc) и обрабатываются после него.
    // В мастер не возвращаются.
    for (auto& a : auxes) {
        if (a.postMaster.load(std::memory_order_relaxed) == 0) continue;
        const unsigned t = a.matrixSrc.load(std::memory_order_relaxed);
        float* mL = masterL;
        float* mR = masterR;
        if (t >= 1 && t < static_cast<unsigned>(Plan::kMaxMatrixTap) && tapFilled[t]) {
            mL = masterTapL[t];
            mR = masterTapR[t];
        }
        detail::runAux(a, mL, mR, frames, /*feedFromMaster=*/true,
                       &master.muteGroupMask);
    }

    // Выходная матрица: источник → физический канал.
    // Порядок источников задаёт PlanMatrix.h; источники НЕ пересекаются
    // (master, сабгруппы, AUX — разные буферы), поэтому суммирование простое.
    for (auto& o : outs) {
        if (o.physOut < 0 || o.physOut >= numOut || !out[o.physOut]) continue;
        float* dst = out[o.physOut];

        if (o.enable[outSrcMasterL(0)].load(std::memory_order_relaxed)) mixNoGain(dst, masterL, n);
        if (o.enable[outSrcMasterR(0)].load(std::memory_order_relaxed)) mixNoGain(dst, masterR, n);

        // Сабгруппы: слот L (outSrcBusL) — левый канал стерео-шины; слот R — правый.
        // Моно-шина (busR == nullptr) отдаёт весь сигнал только через L.
        const int nb = std::min<int>(kMaxBuses, buses.size());
        for (int b = 0; b < nb; ++b) {
            const BusNodeState& bn = buses[static_cast<size_t>(b)];
            const bool leftSlot = o.enable[outSrcBusL(b)].load(std::memory_order_relaxed) != 0;
            const bool rightSlot = o.enable[outSrcBusR(b)].load(std::memory_order_relaxed) != 0;
            if (!leftSlot && !rightSlot) continue;
            // Стерео-шина: L-слот = левый канал, R-слот = правый. Моно-шина
            // (busR == nullptr): весь сигнал в L-слоте.
            if (leftSlot && bn.busL) mixNoGain(dst, bn.busL, n);
            if (rightSlot && bn.busR) mixNoGain(dst, bn.busR, n);
        }

        // AUX: слот L = левый канал (для моно-AUX — единственный буфер),
        // слот R = правый канал стерео-AUX (парный выход).
        const int na = std::min<int>(kMaxAuxes, auxes.size());
        for (int a = 0; a < na; ++a) {
            const AuxNodeState& an = auxes[static_cast<size_t>(a)];
            const bool leftSlot = o.enable[outSrcAuxL(a)].load(std::memory_order_relaxed) != 0;
            const bool rightSlot = o.enable[outSrcAuxR(a)].load(std::memory_order_relaxed) != 0;
            if (!leftSlot && !rightSlot) continue;
            if (leftSlot && an.auxL) mixNoGain(dst, an.auxL, n);
            if (rightSlot && an.auxR) mixNoGain(dst, an.auxR, n);
        }

        const int d = o.pdc.delay;
        if (d > 0) o.pdc.process(dst, dst, n);
    }

    (void)ramp;
    return frames;
}

Plan::~Plan() {
    // PlanArray уничтожает элементы после тела деструктора, поэтому
    // освобождаем ресурсы узлов явно и в детерминированном порядке.
    for (int i = 0; i < strips.size(); ++i) detail::freeStrip(strips[i]);
    for (int i = 0; i < buses.size(); ++i)  detail::freeBus(buses[i]);
    for (int i = 0; i < auxes.size(); ++i)  detail::freeAux(auxes[i]);
    for (int i = 0; i < fx.size(); ++i)     detail::freeFx(fx[i]);
    for (int k = 0; k < master.chainCount; ++k) {
        freeKernelState(master.chain[k].desc, master.chain[k].state);
        master.chain[k].state = nullptr;
        master.chain[k].desc = nullptr;
    }
    master.chainCount = 0;
    for (int i = 0; i < outs.size(); ++i) {
        delete[] outs[i].pdc.buf;
        outs[i].pdc.buf = nullptr;
    }
    delete[] masterL;
    delete[] masterR;
    for (int t = 1; t < kMaxMatrixTap; ++t) {
        delete[] masterTapL[t];
        delete[] masterTapR[t];
    }
}

} // namespace mixg
