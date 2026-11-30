#include "plan/Plan.h"

#include "core/Dsp.h"
#include "plan/BusRun.h"
#include "plan/StripRun.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace mixg {

int Plan::run(const float* const* in, int numIn,
              float* const* out, int numOut,
              int frames) noexcept {
    if (!masterL || !masterR || frames <= 0 || frames > maxFrames) return 0;
    const PFrames n = static_cast<PFrames>(frames);

    // Выходы и мастер.
    for (int c = 0; c < numOut; ++c) {
        if (out[c]) zero(out[c], n);
    }
    zero(masterL, n);
    zero(masterR, n);

    // Шины заранее обнуляем — стрипы накапливают суммы, но пока нет
    // входов в шины, они обязаны быть тишиной.
    for (auto& bus : buses) {
        if (bus.busL) zero(bus.busL, n);
        if (bus.busR) zero(bus.busR, n);
    }

    // Стрипы в порядке исполнения.
    for (const int id : stripOrder) {
        StripNodeState& s = strips[static_cast<size_t>(id)];
        if (s.physInput < 0 || s.physInput >= numIn) continue;
        const float* src = in[s.physInput];
        if (!src) continue;
        detail::runStrip(s, src, masterL, masterR, frames);
    }

    // Шины.
    for (const int id : busOrder) {
        detail::runBus(buses[static_cast<size_t>(id)], masterL, masterR, frames);
    }

    // Мастер: gain и клип.
    const float mg  = dbToLin(masterGainDb);
    const float lim = (limiterThresh > 0.0f) ? std::min(1.0f, dbToLin(limiterThresh)) : 1.0f;
    for (PFrames i = 0; i < n; ++i) {
        float l = masterL[i] * mg;
        float r = masterR[i] * mg;
        if (!std::isfinite(l)) l = 0.0f;
        if (!std::isfinite(r)) r = 0.0f;
        l = std::clamp(l, -lim, lim);
        r = std::clamp(r, -lim, lim);
        masterL[i] = l;
        masterR[i] = r;
    }

    // Выходная матрица.
    for (auto& o : outs) {
        if (o.physOut < 0 || o.physOut >= numOut || !out[o.physOut]) continue;
        float* dst = out[o.physOut];
        if (o.enableMasterL) mixNoGain(dst, masterL, n);
        if (o.enableMasterR) mixNoGain(dst, masterR, n);
        const int nb = std::min<int>(kMaxBuses, static_cast<int>(buses.size()));
        for (int b = 0; b < nb; ++b) {
            if (o.enableBus[b] && buses[static_cast<size_t>(b)].busL) {
                mixNoGain(dst, buses[static_cast<size_t>(b)].busL, n);
            }
        }
        // Задержка выхода: PDC выхода применяется только если задана.
        if (o.delaySamples > 0) {
            o.pdc.delay = o.delaySamples;
            o.pdc.process(dst, dst, n);
        }
    }

    return frames;
}

Plan::~Plan() {
    for (auto& s : strips) detail::freeStrip(s);
    for (auto& b : buses)  detail::freeBus(b);
    for (auto& o : outs) {
        delete[] o.pdc.buf;
        o.pdc.buf = nullptr;
    }
    delete[] masterL;
    delete[] masterR;
}

} // namespace mixg
