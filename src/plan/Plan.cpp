#include "plan/Plan.h"

#include "core/Dsp.h"
#include "plan/BusRun.h"
#include "plan/PlanRouting.h"
#include "plan/StripRun.h"
#include "plan/Solo.h"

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

    // Снимок соло-состояния: два атомика на блок.
    const int   soloCount  = master.soloCount.load(std::memory_order_relaxed);
    const float soloMuteDb = master.soloMuteDb.load(std::memory_order_relaxed);

    // Стрипы.
    for (const int id : stripOrder) {
        StripNodeState& s = strips[static_cast<size_t>(id)];
        if (s.physInput < 0 || s.physInput >= numIn) continue;
        const float* src = in[s.physInput];
        if (!src) continue;
        detail::runStrip(s, src,
                         detail::stripTargets(*this, id, soloCount, soloMuteDb), frames);
    }

    // Шины — в топологическом порядке (дети раньше родителей).
    for (const int id : busOrder) {
        BusNodeState& b = buses[static_cast<size_t>(id)];
        if (!b.mainOn.load(std::memory_order_relaxed)) continue;
        float* destL = nullptr;
        float* destR = nullptr;
        detail::busDestination(*this, id, &destL, &destR);
        detail::runBus(b, destL, destR,
                       busSoloAttenuation(b, soloCount, soloMuteDb), frames);
    }

    // Мастер: gain и клип. Параметры читаются один раз на блок.
    const float gainTarget = dbToLin(master.gainDb.load(std::memory_order_relaxed));
    const float thrDb      = master.limiterThresh.load(std::memory_order_relaxed);
    const float limTarget  = (thrDb > 0.0f) ? std::min(1.0f, dbToLin(thrDb)) : 1.0f;

    const float gStep = (gainTarget - master.curGain) / static_cast<float>(n);
    const float lStep = (limTarget  - master.curLim)  / static_cast<float>(n);

    float g   = master.curGain;
    float lim = master.curLim;
    for (PFrames i = 0; i < n; ++i) {
        g   += gStep;
        lim += lStep;
        float l = masterL[i] * g;
        float r = masterR[i] * g;
        if (!std::isfinite(l)) l = 0.0f;
        if (!std::isfinite(r)) r = 0.0f;
        l = std::clamp(l, -lim, lim);
        r = std::clamp(r, -lim, lim);
        masterL[i] = l;
        masterR[i] = r;
    }
    master.curGain = gainTarget;
    master.curLim  = limTarget;

    // Метр мастера
    {
        float peak = peakOf(masterL, n);
        const float pr = peakOf(masterR, n);
        if (pr > peak) peak = pr;
        master.masterPeak.store(peak, std::memory_order_relaxed);
        master.masterPeakDb.store(peak > 1e-6f ? 20.0f * std::log10(peak) : -60.0f,
                                  std::memory_order_relaxed);
    }

    // Выходная матрица.
    for (auto& o : outs) {
        if (o.physOut < 0 || o.physOut >= numOut || !out[o.physOut]) continue;
        float* dst = out[o.physOut];

        if (o.enableMasterL.load(std::memory_order_relaxed)) mixNoGain(dst, masterL, n);
        if (o.enableMasterR.load(std::memory_order_relaxed)) mixNoGain(dst, masterR, n);

        const int nb = std::min<int>(kMaxBuses, buses.size());
        for (int b = 0; b < nb; ++b) {
            if (!o.enableBus[b].load(std::memory_order_relaxed)) continue;
            const float* src = buses[static_cast<size_t>(b)].busL;
            if (src) mixNoGain(dst, src, n);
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
    for (int i = 0; i < outs.size(); ++i) {
        delete[] outs[i].pdc.buf;
        outs[i].pdc.buf = nullptr;
    }
    delete[] masterL;
    delete[] masterR;
}

} // namespace mixg
