// MIX.G — исполняемый план. Публикуется control-стороной атомарно;
// RT-поток только читает и исполняет. После публикации план иммутабелен,
// кроме атомарных параметров узлов (fast-path).
#pragma once

#include "core/Types.h"
#include "plan/PlanArray.h"
#include "plan/PlanNodes.h"

#include <vector>

namespace mixg {

struct Plan final {
    uint64_t revision   = 0;
    int      sampleRate = 48000;
    int      period     = 64;
    int      maxFrames  = 64;
    int      latencySamples = 0;   // суммарная задержка системы (PDC)

    PlanArray<StripNodeState>  strips;
    std::vector<int>           stripOrder;
    PlanArray<BusNodeState>    buses;
    std::vector<int>           busOrder;
    PlanArray<AuxNodeState>    auxes;
    PlanArray<FxNodeState>     fx;
    PlanArray<OutputNodeState> outs;

    MasterNodeState master;

    float* masterL = nullptr;
    float* masterR = nullptr;

    // Снимки мастера для «режима матрицы» AUX (matrixSrc):
    //   0 — post-fader (сам masterL/R, отдельного буфера нет)
    //   1 — pre-fader (после мастер-цепи, до gain/pan/limiter)
    //   2 — master input (до цепи вставок мастера)
    // Выделяются на compile (по maxFrames); заполняются в Plan::run только
    // если на эту точку есть хотя бы один AUX в режиме матрицы.
    static constexpr int kMaxMatrixTap = 3;
    float* masterTapL[kMaxMatrixTap]{};
    float* masterTapR[kMaxMatrixTap]{};

    // Шина назначения по плоскому индексу (0..kAuxBase-1 — сабгруппа,
    // kAuxBase.. — AUX, kFxBase.. — FX). nullptr вне диапазона.
    // Нужна чтобы стрип не знал, в какой массив положить посыл.
    float* destL[kMaxDestBuses]{};
    float* destR[kMaxDestBuses]{};

    Plan() = default;
    Plan(const Plan&)            = delete;
    Plan& operator=(const Plan&) = delete;
    Plan(Plan&&)                 = delete;
    Plan& operator=(Plan&&)      = delete;
    ~Plan();

    // Ядро исполнения. RT-safe, noexcept, без аллокаций.
    int run(const float* const* in, int numIn,
            float* const* out, int numOut,
            int frames) noexcept;
};

} // namespace mixg
