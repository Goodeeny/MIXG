#include "plan/PlanRouting.h"
#include "plan/Solo.h"

namespace mixg::detail {

bool layoutRouting(Plan& plan) noexcept {
    const int n = plan.buses.size();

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

    // Индексы в маршрутах не должны выходить за пределы плана.
    for (int i = 0; i < plan.strips.size(); ++i) {
        const StripNodeState& s = plan.strips[i];
        for (int k = 0; k < s.sendCount; ++k) {
            if (s.sendBus[k] >= n) return false;
        }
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
        if (b < plan.buses.size()) {
            t.busL[b] = plan.buses[b].busL;
            t.busR[b] = plan.buses[b].busR;
        }
    }

    t.soloAttn = stripSoloAttenuation(s, soloCount, soloMuteDb);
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
