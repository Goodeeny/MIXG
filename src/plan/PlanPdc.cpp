#include "plan/PlanPdc.h"

#include "plan/PlanRouting.h"

#include <algorithm>

namespace mixg::detail {
namespace {

// Собственная задержка стрипа до его выхода (main и посылы несут одно и то же).
inline int stripOwn(const StripNodeState& s) noexcept {
    return s.inputDelaySamples + s.ownLatency;
}

} // namespace

void layoutPdc(Plan& plan) noexcept {
    const int nBuses = plan.buses.size();

    // 1. Глубина каждой шины до мастера (обратный топо-порядок: родитель готов).
    int busDepth[kMaxBuses]{};
    for (int i = plan.busOrder.size() - 1; i >= 0; --i) {
        const int b = plan.busOrder[static_cast<size_t>(i)];
        const BusNodeState& bus = plan.buses[b];
        int full = bus.ownLatency;
        if (bus.outTarget >= 0 && bus.outTarget < nBuses) full += busDepth[bus.outTarget];
        busDepth[b] = full;
    }

    // 2. Полная задержка каждой ветки до точки суммирования «мастер».
    //    Стрип, идущий в группу, тянет за собой всю глубину этой группы.
    int maxToMaster = 0;
    for (const int id : plan.stripOrder) {
        const StripNodeState& s = plan.strips[id];
        const int full = stripOwn(s) +
            ((s.mainIn >= 0 && s.mainIn < nBuses) ? busDepth[s.mainIn] : 0);
        maxToMaster = std::max(maxToMaster, full);
    }
    for (int b = 0; b < nBuses; ++b) maxToMaster = std::max(maxToMaster, busDepth[b]);

    // 3. AUX и FX разветвляют сигнал стрипа так же, как основная ветка.
    //    Стрип везёт ОДНО собственное PDC на все выходы, поэтому его буфер
    //    обязан дотянуть самую длинную ветку — включая path через FX.
    int maxFxDepth = 0;
    for (int f = 0; f < plan.fx.size(); ++f)
        maxFxDepth = std::max(maxFxDepth, plan.fx[f].ownLatency);
    const int maxBranch = std::max(maxToMaster, maxFxDepth);

    for (const int id : plan.stripOrder) {
        StripNodeState& s = plan.strips[id];
        const int full = stripOwn(s) +
            ((s.mainIn >= 0 && s.mainIn < nBuses) ? busDepth[s.mainIn] : 0);
        const int need = std::max(0, maxBranch - full);
        s.pdc.L.delay = std::min(need, s.pdc.L.size - 1);
        s.pdc.R.delay = s.pdc.L.delay;
    }

    // 4. Шины: дополняем вход шины так, чтобы её выход совпадал с мастером.
    //    Это выравнивает иерархию групп: дочерняя шина уже выровнена по входу.
    for (int b = 0; b < nBuses; ++b) {
        BusNodeState& bus = plan.buses[b];
        const int need = std::max(0, maxToMaster - busDepth[b]);
        bus.pdc.L.delay = std::min(need, bus.pdc.L.size - 1);
        bus.pdc.R.delay = bus.pdc.L.delay;
    }

    // 5. FX: их выход возвращается в мастер — выравниваем по самой длинной
    //    ветке, иначе wet окажется раньше/позже dry.
    for (int f = 0; f < plan.fx.size(); ++f) {
        FxNodeState& node = plan.fx[f];
        const int need = std::max(0, maxBranch - node.ownLatency);
        node.pdc.L.delay = std::min(need, node.pdc.L.size - 1);
        node.pdc.R.delay = node.pdc.L.delay;
    }

    // 6. AUX: путь до физических выходов — только их собственная цепочка,
    //    поэтому выравниваем между собой все AUX, чтобы мониторы были
    //    в фазе друг с другом.
    int maxAuxLatency = 0;
    for (int a = 0; a < plan.auxes.size(); ++a)
        maxAuxLatency = std::max(maxAuxLatency, plan.auxes[a].ownLatency);
    for (int a = 0; a < plan.auxes.size(); ++a) {
        AuxNodeState& node = plan.auxes[a];
        const int need = std::max(0, maxAuxLatency - node.ownLatency);
        node.pdc.L.delay = std::min(need, node.pdc.L.size - 1);
        node.pdc.R.delay = node.pdc.L.delay;
    }

    // 7. Выходы: выравниваем разницу фиксированных задержек между парами.
    int maxOut = 0;
    for (int i = 0; i < plan.outs.size(); ++i) {
        if (plan.outs[i].physOut < 0) continue;
        maxOut = std::max(maxOut, plan.outs[i].delaySamples.load(std::memory_order_relaxed));
    }
    for (int i = 0; i < plan.outs.size(); ++i) {
        OutputNodeState& o = plan.outs[i];
        if (o.physOut < 0) continue;
        const int d = o.delaySamples.load(std::memory_order_relaxed);
        const int extra = std::max(0, maxOut - d);
        o.pdc.delay = std::min(extra, o.pdc.size - 1);
    }

    plan.latencySamples = maxBranch + maxOut;
}

} // namespace mixg::detail
