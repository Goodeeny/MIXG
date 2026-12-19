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

    // Мастер: сначала цепочка вставок (EQ/комп/гейт мастера), затем gain,
    // панорама и клип. Параметры читаются один раз на блок.
    if (master.chainCount > 0)
        detail::runChain(master.chain, master.chainCount, masterL, masterR,
                         static_cast<PFrames>(n));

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

    // Метр мастера: sample-peak + ballistics + true-peak + K-meter.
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

        // True-peak (4× oversampling) — inter-sample clip детектится точнее.
        const float tpL = truePeakBlock(masterL, n, master.tpStateL);
        const float tpR = truePeakBlock(masterR, n, master.tpStateR);
        const float tp = tpL > tpR ? tpL : tpR;
        const float tpDb = tp > 1e-6f ? 20.0f * std::log10(tp) : -120.0f;
        master.masterTpSmooth = (tpDb > master.masterTpSmooth) ? tpDb
                                  : std::max(-120.0f, master.masterTpSmooth - fall);
        master.masterTruePeakDb.store(master.masterTpSmooth, std::memory_order_relaxed);
        if (tp > 1.0f) master.masterTpClip.store(1, std::memory_order_relaxed);

        // K-meter (K-20): интегральная мощность с обрезкой тишины (gate -70 dB).
        {
            float pow = 0.0f;
            for (PFrames i = 0; i < n; ++i) {
                pow += masterL[i] * masterL[i] + masterR[i] * masterR[i];
            }
            pow /= (2.0f * static_cast<float>(n));
            // сглаживание (RMS-окно ~300 мс) и гейт
            const float a = 1.0f - std::exp(-static_cast<float>(n) / (0.3f * static_cast<float>(rate)));
            master.kSmoothPow += a * (pow - master.kSmoothPow);
            float kdb = master.kSmoothPow > 1e-12f ? 10.0f * std::log10(master.kSmoothPow) : -120.0f;
            if (kdb < -70.0f) kdb = -70.0f;  // gate
            kdb += 20.0f;  // K-20: +20 дБ headroom
            master.masterKmeterDb.store(kdb, std::memory_order_relaxed);
        }

        // LUFS (BS.1770): K-weighting → блоки по 100 мс → momentary/short/integrated.
        {
            const int blk = rate / 10;   // 100 мс блок
            double sq = 0.0;
            for (PFrames i = 0; i < n; ++i) {
                const float l = master.lufsK[0].process(masterL[i]);
                const float r = master.lufsK[1].process(masterR[i]);
                sq += double(l) * l + double(r) * r;
            }
            master.lufsBlkSq += sq;
            master.lufsBlkCnt += static_cast<int>(n);
            if (master.lufsBlkCnt >= blk) {
                // средняя мощность блока по каналам
                const double pw = master.lufsBlkSq / (double(master.lufsBlkCnt) * 2.0);
                const float blockLufs = pw > 1e-12 ? -0.691f + 10.0f * std::log10((float)pw) : -200.0f;
                master.lufsBlkSq = 0.0; master.lufsBlkCnt = 0;
                // кольцо (для short 30 блоков = 3 с)
                master.lufsRing[master.lufsRingPos] = (float)pw;
                master.lufsRingPos = (master.lufsRingPos + 1) % 30;
                // momentary = последние 4 блока (400 мс)
                double msum = 0; int mcnt = 0;
                for (int k = 1; k <= 4; ++k) {
                    double v = master.lufsRing[(master.lufsRingPos - k + 30) % 30];
                    if (v > 0) { msum += v; ++mcnt; }
                }
                if (mcnt) {
                    float mdb = (float)(-0.691 + 10.0 * std::log10(msum / mcnt));
                    master.lufsMomentary.store(mdb, std::memory_order_relaxed);
                }
                // short = 30 блоков (3 с)
                double ssum = 0; int scnt = 0;
                for (int k = 0; k < 30; ++k) { double v = master.lufsRing[k]; if (v > 0) { ssum += v; ++scnt; } }
                if (scnt) {
                    float sdb = (float)(-0.691 + 10.0 * std::log10(ssum / scnt));
                    master.lufsShort.store(sdb, std::memory_order_relaxed);
                }
                // integrated: absolute gate −70 LUFS, накопление
                if (blockLufs > -70.0f) {
                    master.lufsIntSum += pw;
                    master.lufsIntCnt += 1;
                    float idb = (float)(-0.691 + 10.0 * std::log10(master.lufsIntSum / master.lufsIntCnt));
                    master.lufsIntegrated.store(idb, std::memory_order_relaxed);
                }
            }
        }
    }

    // AUX в «режиме матрицы» (postMaster): питаются посчитанным мастером
    // (post-master) и обрабатываются после него. В мастер не возвращаются.
    for (auto& a : auxes) {
        if (a.postMaster.load(std::memory_order_relaxed) != 0)
            detail::runAux(a, masterL, masterR, frames, /*feedFromMaster=*/true,
                           &master.muteGroupMask);
    }

    // Моно-мастер (Main M/C, как в X32): из суммы L/R стерео-мастера
    // (post). mode: 1 = sum (L+R)/2, 2 = diff (L−R)/2, 0 = выкл.
    // Своя цепочка слотов + фейдер. Вывод — через выходную матрицу.
    {
        const int mode = monoMaster.mode.load(std::memory_order_relaxed);
        if (monoMaster.mono && mode != 0) {
            for (PFrames i = 0; i < n; ++i) {
                const float m = (mode == 2)
                    ? (masterL[i] - masterR[i]) * 0.5f
                    : (masterL[i] + masterR[i]) * 0.5f;
                monoMaster.mono[i] = m;
            }
            if (monoMaster.chainCount > 0)
                detail::runChain(monoMaster.chain, monoMaster.chainCount,
                                 monoMaster.mono, monoMaster.mono, n);
            // Фейдер + mute (ramp по сэмплам, как у других узлов).
            const float gT = dbToLin(monoMaster.gainDb.load(std::memory_order_relaxed));
            const float mT = monoMaster.mute.load(std::memory_order_relaxed) ? 0.0f : 1.0f;
            const float invN = 1.0f / static_cast<float>(n);
            const float dG = (gT - monoMaster.curGain) * invN;
            const float dM = (mT - monoMaster.curMute) * invN;
            float g = monoMaster.curGain, gm = monoMaster.curMute;
            float pk = 0.0f;
            for (PFrames i = 0; i < n; ++i) {
                g += dG; gm += dM;
                float v = monoMaster.mono[i] * g * gm;
                if (!std::isfinite(v)) v = 0.0f;
                monoMaster.mono[i] = v;
                const float a = std::fabs(v); if (a > pk) pk = a;
            }
            monoMaster.curGain = gT; monoMaster.curMute = mT;
            // Метр (PPM 20 дБ/с).
            const int rate = sampleRate > 0 ? sampleRate : 48000;
            const float fall = 20.0f * static_cast<float>(n) / static_cast<float>(rate);
            const float db = pk > 1e-6f ? 20.0f * std::log10(pk) : -120.0f;
            monoMaster.meterSmooth = (db > monoMaster.meterSmooth) ? db
                                    : std::max(-120.0f, monoMaster.meterSmooth - fall);
            monoMaster.meterPeakDb.store(monoMaster.meterSmooth, std::memory_order_relaxed);
        }
    }

    // Выходная матрица: источник → физический канал.
    // Порядок источников задаёт PlanMatrix.h; источники НЕ пересекаются
    // (master, сабгруппы, AUX — разные буферы), поэтому суммирование простое.
    for (auto& o : outs) {
        if (o.physOut < 0 || o.physOut >= numOut || !out[o.physOut]) continue;
        float* dst = out[o.physOut];

        if (o.enable[outSrcMasterL(0)].load(std::memory_order_relaxed)) mixNoGain(dst, masterL, n);
        if (o.enable[outSrcMasterR(0)].load(std::memory_order_relaxed)) mixNoGain(dst, masterR, n);
        if (monoMaster.mono && o.enable[outSrcMonoMaster(0)].load(std::memory_order_relaxed)
            && monoMaster.mode.load(std::memory_order_relaxed) != 0)
            mixNoGain(dst, monoMaster.mono, n);

        const int nb = std::min<int>(kMaxBuses, buses.size());
        for (int b = 0; b < nb; ++b) {
            if (!o.enable[outSrcBus(b)].load(std::memory_order_relaxed)) continue;
            const float* src = buses[static_cast<size_t>(b)].busL;
            if (src) mixNoGain(dst, src, n);
        }

        const int na = std::min<int>(kMaxAuxes, auxes.size());
        for (int a = 0; a < na; ++a) {
            if (!o.enable[outSrcAux(a)].load(std::memory_order_relaxed)) continue;
            const AuxNodeState& an = auxes[static_cast<size_t>(a)];
            // Моно-выход: (L+R)/2 — без веса 0.5 моно-выход удваивает уровень.
            if (an.auxL && an.auxR) {
                // Стерео-AUX в моно-выход: (L+R)/2 — без веса 0.5 моно удваивает.
                mixWithGain(dst, an.auxL, n, 0.5f);
                mixWithGain(dst, an.auxR, n, 0.5f);
            } else if (an.auxL) {
                // МОНО-AUX: один буфер, суммировать не с чем — 0.5 дал бы −6 дБ.
                mixNoGain(dst, an.auxL, n);
            }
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
    // Моно-мастер: ядро цепочки + буфер.
    for (int k = 0; k < monoMaster.chainCount; ++k) {
        freeKernelState(monoMaster.chain[k].desc, monoMaster.chain[k].state);
        monoMaster.chain[k].state = nullptr;
        monoMaster.chain[k].desc = nullptr;
    }
    monoMaster.chainCount = 0;
    delete[] monoMaster.mono; monoMaster.mono = nullptr;
    for (int i = 0; i < outs.size(); ++i) {
        delete[] outs[i].pdc.buf;
        outs[i].pdc.buf = nullptr;
    }
    delete[] masterL;
    delete[] masterR;
}

} // namespace mixg
