#include "plan/PlanRouting.h"
#include "plan/Solo.h"

namespace mixg::detail {

bool layoutRouting(Plan& plan) noexcept {
    const int n = plan.buses.size();
    // Петля возможна только среди сабгрупп: шина ссылается на другую сабгруппу.
    // AUX/FX в этот граф не входят и в качестве родителя не участвуют.
    for (int b = 0; b < n; ++b) {
        const int parent = plan.buses[b].outTarget;
        if (parent < -1 || parent >= n) return false;
    }

    // Топологический порядок: родитель обрабатывается ПОСЛЕ дочерней.
    // Ребро идёт от ребёнка к родителю; в очередь попадают «листья»
    // (шины, в которые никто не вливается). Алгоритм Кана на in-degree.
    int inDegree[kMaxBuses]{};   // сколько детей вливается в шину

    for (int b = 0; b < n; ++b) {
        const int parent = plan.buses[b].outTarget;
        if (parent >= 0 && parent < n) ++inDegree[parent];   // родитель ждёт ребёнка
    }

    // Старт — шины без детей (листья).
    int queue[kMaxBuses];
    int head = 0, tail = 0;
    for (int b = 0; b < n; ++b) {
        if (inDegree[b] == 0) queue[tail++] = b;
    }

    plan.busOrder.clear();
    while (head < tail) {
        const int b = queue[head++];
        plan.busOrder.push_back(b);
        // После листа снимаем его с ожидания у родителя.
        const int parent = plan.buses[b].outTarget;
        if (parent >= 0 && parent < n && --inDegree[parent] == 0) {
            queue[tail++] = parent;
        }
    }

    // Не все узлы вышли из очереди — цикл в графе шин.
    if (plan.busOrder.size() != static_cast<size_t>(n)) return false;

    // Плоская таблица назначений: индекс = пространство Types.h.
    for (int i = 0; i < kMaxDestBuses; ++i) {
        plan.destL[i] = nullptr;
        plan.destR[i] = nullptr;
    }
    for (int b = 0; b < n; ++b) {
        plan.destL[b] = plan.buses[b].busL;
        plan.destR[b] = plan.buses[b].busR;
    }
    for (int a = 0; a < plan.auxes.size(); ++a) {
        const int idx = kAuxBase + a;
        plan.destL[idx] = plan.auxes[a].auxL;
        plan.destR[idx] = plan.auxes[a].auxR;
    }
    for (int f = 0; f < plan.fx.size(); ++f) {
        const int idx = kFxBase + f;
        plan.destL[idx] = plan.fx[f].fxL;
        plan.destR[idx] = plan.fx[f].fxR;
    }

    // Индексы в маршрутах не должны выходить за пределы плана.
    for (int i = 0; i < plan.strips.size(); ++i) {
        const StripNodeState& s = plan.strips[i];
        for (int k = 0; k < s.sendCount; ++k) {
            if (s.sendBus[k] >= kMaxDestBuses) return false;
        }
        // main уходит только в сабгруппу или мастер, в AUX/FX — нет.
        if (s.mainIn >= n) return false;
    }

    return true;
}

MixTargets stripTargets(const Plan& plan, int stripId, int soloCount,
                        float soloMuteDb) noexcept {
    MixTargets t;
    if (stripId < 0 || stripId >= plan.strips.size()) return t;

    const StripNodeState& s = plan.strips[stripId];

    if (s.mainIn < 0) {
        t.mainL = plan.masterL;
        t.mainR = plan.masterR;
    } else if (s.mainIn < plan.buses.size()) {
        t.mainL = plan.buses[s.mainIn].busL;
        t.mainR = plan.buses[s.mainIn].busR;
    }

    for (int k = 0; k < s.sendCount; ++k) {
        const int b = s.sendBus[k];
        if (b < kMaxDestBuses) {
            t.destL[b] = plan.destL[b];
            t.destR[b] = plan.destR[b];
        }
    }

    t.soloAttn = stripSoloAttenuation(s, soloCount, soloMuteDb);
    const int g = s.muteGroup.load(std::memory_order_relaxed);
    if (g >= 0 && g < 32) {
        const uint32_t mask = plan.master.muteGroupMask.load(std::memory_order_relaxed);
        t.groupMuted = (mask & (1u << g)) != 0;
    }
    return t;
}

void busDestination(const Plan& plan, int busId, float** destL, float** destR) noexcept {
    *destL = nullptr;
    *destR = nullptr;
    if (busId < 0 || busId >= plan.buses.size()) return;

    const int parent = plan.buses[busId].outTarget;
    if (parent < 0) {
        *destL = plan.masterL;
        *destR = plan.masterR;
    } else if (parent < plan.buses.size()) {
        *destL = plan.buses[parent].busL;
        *destR = plan.buses[parent].busR;
    }
}

} // namespace mixg::detail
