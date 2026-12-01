#include "plan/PlanPdc.h"

#include <algorithm>

namespace mixg::detail {
namespace {

// Собственная задержка стрипа до точки суммирования в мастер.
inline int stripLatency(const StripNodeState& s) noexcept {
    return s.inputDelaySamples + s.ownLatency;
}

inline int busLatency(const BusNodeState& b) noexcept {
    return b.ownLatency;
}

} // namespace

void layoutPdc(Plan& plan) noexcept {
    // --- проход 1: максимум по пути «стрип → шина → мастер» и «шина → мастер».
    int maxChain = 0;
    for (const int id : plan.stripOrder) {
        const StripNodeState& s = plan.strips[id];
        maxChain = std::max(maxChain, stripLatency(s));
    }
    // Шины стоят после стрипов в пути к мастеру: учитываем накопление.
    for (const int id : plan.busOrder) {
        const BusNodeState& b = plan.buses[id];
        maxChain = std::max(maxChain, busLatency(b));
    }

    // --- проход 2: дополняем каждую ветку до maxChain.
    for (const int id : plan.stripOrder) {
        StripNodeState& s = plan.strips[id];
        const int need = std::max(0, maxChain - stripLatency(s));
        s.pdc.L.delay = std::min(need, s.pdc.L.size - 1);
        s.pdc.R.delay = s.pdc.L.delay;
    }
    for (const int id : plan.busOrder) {
        BusNodeState& b = plan.buses[id];
        const int need = std::max(0, maxChain - busLatency(b));
        b.pdc.L.delay = std::min(need, b.pdc.L.size - 1);
        b.pdc.R.delay = b.pdc.L.delay;
    }

    // Выходы: компенсируем разницу фиксированных задержек пользователя,
    // чтобы стерео-пары не расходились во времени.
    int maxOut = 0;
    for (const auto& o : plan.outs) {
        if (o.physOut >= 0) maxOut = std::max(maxOut, o.delaySamples.load(std::memory_order_relaxed));
    }
    for (auto& o : plan.outs) {
        if (o.physOut < 0) continue;
        const int d = o.delaySamples.load(std::memory_order_relaxed);
        const int extra = std::max(0, maxOut - d);
        o.pdc.delay = std::min(extra, o.pdc.size - 1);
    }

    plan.latencySamples = maxChain + maxOut;
}

int totalLatency(const Plan& plan) noexcept {
    return plan.latencySamples;
}

} // namespace mixg::detail
