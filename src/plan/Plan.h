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
    MonoMasterNodeState monoMaster;   // Main M/C (X32-подобная моно-шина)

    float* masterL = nullptr;
    float* masterR = nullptr;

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
