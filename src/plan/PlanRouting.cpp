#include "plan/PlanRouting.h"
#include "plan/Solo.h"

#include <algorithm>

namespace mixg::detail {
namespace {

// Топологическая сортировка узлов ДОМЕНА по рёбрам сайдчейна.
//
// Ребро source → node означает: чтобы ключ узла был готов, источник
// обязан отработать РАНЬШЕ. Цикл (в т.ч. самоссылка) — ошибка.
//
// Существующий порядок используется как стартовая точка, чтобы без
// сайдчейнов ничего не поменялось (важно для PDC и стабильности UI).
//
// edges — для узла id: какие узлы домена являются его ключом.
bool topoBySidechain(const std::vector<int>& base, int count,
                     const std::vector<std::pair<int, int>>& edges,
                     std::vector<int>* out) noexcept {
    if (edges.empty()) {
        *out = base;
        return true;
    }

    int inDegree[kMaxStrips]{};   // общий предел для обоих доменов
    int adjacency[kMaxStrips][kMaxStrips]{};   // редко используется (≤64)
    if (count > kMaxStrips) return false;

    std::vector<uint8_t> present(static_cast<size_t>(count), 0);
    for (int id : base) if (id >= 0 && id < count) present[static_cast<size_t>(id)] = 1;

    for (const auto& e : edges) {
        const int src = e.first, dst = e.second;
        if (src < 0 || src >= count || dst < 0 || dst >= count) return false;
        if (!present[static_cast<size_t>(src)] || !present[static_cast<size_t>(dst)]) return false;
        adjacency[src][dst] = 1;      // src → dst
        ++inDegree[dst];
    }

    int queue[kMaxStrips];
    int head = 0, tail = 0;
    // Порядок сохранения стабильности: берём из base, а не по индексам.
    for (int id : base) {
        if (id >= 0 && id < count && inDegree[id] == 0) queue[tail++] = id;
    }

    out->clear();
    out->reserve(base.size());
    while (head < tail) {
        const int id = queue[head++];
        out->push_back(id);
        // Приоритет — тоже по base (стабильность).
        for (int j = 0; j < count; ++j) {
            if (adjacency[id][j] && --inDegree[j] == 0) queue[tail++] = j;
        }
    }

    // Не все вышли — цикл в графе сайдчейнов.
    if (out->size() != base.size()) return false;
    return true;
}

} // namespace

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
    // Правило маршрутизации: сабгруппа и FX посылают ТОЛЬКО в AUX.
    for (int b = 0; b < n; ++b) {
        const BusNodeState& bus = plan.buses[b];
        for (int k = 0; k < bus.sendCount; ++k) {
            const int d = bus.sendBus[k];
            if (d < kAuxBase || d >= kFxBase) return false;
        }
    }
    for (int f = 0; f < plan.fx.size(); ++f) {
        const FxNodeState& fx = plan.fx[f];
        for (int k = 0; k < fx.sendCount; ++k) {
            const int d = fx.sendBus[k];
            if (d < kAuxBase || d >= kFxBase) return false;
        }
    }

    // --- Сайдчейн: топосортировка внутри доменов ---
    //
    // Домены изолированы по построению: стрипы исполняются ДО всех шин,
    // и кросс-доменные рёбра отклоняются API. Поэтому достаточно
    // упорядочить каждый домен отдельно по рёбрам сайдчейна.
    //
    // Рёбра строятся из scSource слота: источник и приёмник — в ОДНОМ
    // домене приёмника (индексы уже нормализованы в compile).

    // 1) Каналы: клиент — тот, чей слот слушает чужой канал.
    {
        std::vector<std::pair<int, int>> edges;   // source → strip
        for (int i = 0; i < plan.strips.size(); ++i) {
            const StripNodeState& s = plan.strips[i];
            for (int k = 0; k < s.chainCount; ++k) {
                const int src = s.chain[k].scSource;
                if (src < 0) continue;
                edges.emplace_back(src, i);
            }
        }
        std::vector<int> ordered;
        if (!topoBySidechain(plan.stripOrder, static_cast<int>(plan.strips.size()),
                             edges, &ordered))
            return false;
        plan.stripOrder.swap(ordered);
    }

    // 2) Шины: base уже топосортирован по outTarget. Рёбра сайдчейна
    //    добавляются сверх и не должны противоречить иерархии... но могут
    //    (A питает B по outTarget, B слушает A по сайдчейну — норма).
    //    Пэтому строим единый граф: outTarget + сайдчейн.
    {
        std::vector<std::pair<int, int>> edges;   // source → bus
        for (int b = 0; b < n; ++b) {
            const BusNodeState& bus = plan.buses[b];
            for (int k = 0; k < bus.chainCount; ++k) {
                const int src = bus.chain[k].scSource;
                if (src < 0) continue;
                edges.emplace_back(src, b);
            }
        }
        std::vector<int> ordered;
        if (!topoBySidechain(plan.busOrder, n, edges, &ordered)) return false;
        plan.busOrder.swap(ordered);
    }

    // 3) Связываем источники ключа указателями на их буферы (control-поток).
    for (int i = 0; i < plan.strips.size(); ++i) {
        StripNodeState& s = plan.strips[i];
        for (int k = 0; k < s.chainCount; ++k) {
            ChainNode& nd = s.chain[k];
            if (nd.scSource < 0 || nd.scSource >= plan.strips.size()) { nd.scBuf = nullptr; continue; }
            const StripNodeState& src = plan.strips[nd.scSource];
            nd.scBuf = src.scKey;
            // Нет буфера у источника — откатываемся на SELF (свой сигнал),
            // а не глушим ключ совсем (OFF значит «динамика не срабатывает»).
            if (!nd.scBuf) nd.scSource = -1;
        }
    }
    for (int b = 0; b < n; ++b) {
        BusNodeState& bus = plan.buses[b];
        for (int k = 0; k < bus.chainCount; ++k) {
            ChainNode& nd = bus.chain[k];
            if (nd.scSource < 0 || nd.scSource >= n) { nd.scBuf = nullptr; continue; }
            nd.scBuf = plan.buses[nd.scSource].scKey;
            if (!nd.scBuf) nd.scSource = -1;   // нет буфера — SELF
        }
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
            t.destPan[b] = s.sendPan[k].load(std::memory_order_relaxed);
            // Моно-назначение: AUX без правого буфера.
            if (b >= kAuxBase && b < kFxBase) {
                const int a = b - kAuxBase;
                if (a >= 0 && a < plan.auxes.size() && !plan.auxes[a].auxR)
                    t.destMono[b] = 1;
            }
        }
    }

    t.soloAttn = stripSoloAttenuation(s, soloCount, soloMuteDb);
    t.rate = plan.sampleRate;
    const int g = s.muteGroup.load(std::memory_order_relaxed);
    if (g >= 0 && g < 32) {
        const uint32_t mask = plan.master.muteGroupMask.load(std::memory_order_relaxed);
        t.groupMuted = (mask & (1u << g)) != 0;
    }
    return t;
}

// Посылы сабгруппы/AUX/FX → только AUX-назначения. Заполняет destL/destR/destPan/
// destMono для AUX-индексов (kAuxBase..kFxBase-1).
static void fillAuxSends(const Plan& plan, int sendCount, const uint8_t* sendBus,
                         const std::atomic<float>* sendPan, MixTargets& t) noexcept {
    for (int k = 0; k < sendCount; ++k) {
        const int b = sendBus[k];
        if (b < kAuxBase || b >= kFxBase) continue;
        t.destL[b] = plan.destL[b];
        t.destR[b] = plan.destR[b];
        t.destPan[b] = sendPan[k].load(std::memory_order_relaxed);
        const int a = b - kAuxBase;
        if (a >= 0 && a < plan.auxes.size() && !plan.auxes[a].auxR)
            t.destMono[b] = 1;
    }
}

MixTargets busSendTargets(const Plan& plan, int busId) noexcept {
    MixTargets t;
    if (busId < 0 || busId >= plan.buses.size()) return t;
    const BusNodeState& b = plan.buses[busId];
    fillAuxSends(plan, b.sendCount, b.sendBus, b.sendPan, t);
    t.rate = plan.sampleRate;
    return t;
}

MixTargets fxSendTargets(const Plan& plan, int fxId) noexcept {
    MixTargets t;
    if (fxId < 0 || fxId >= plan.fx.size()) return t;
    const FxNodeState& f = plan.fx[fxId];
    fillAuxSends(plan, f.sendCount, f.sendBus, f.sendPan, t);
    t.rate = plan.sampleRate;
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
