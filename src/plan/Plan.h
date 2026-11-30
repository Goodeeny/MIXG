// MIX.G — исполняемый план. Публикуется control-стороной атомарно;
// RT-поток только читает и исполняет. После публикации план иммутабелен.
#pragma once

#include "core/Types.h"
#include "plan/PlanNodes.h"

#include <vector>

namespace mixg {

// План — единственная единица, которую видит RT-поток.
struct Plan final {
    uint64_t revision   = 0;
    int      sampleRate = 48000;
    int      period     = 64;
    int      maxFrames  = 64;

    std::vector<StripNodeState>  strips;
    std::vector<int>             stripOrder;   // порядок исполнения
    std::vector<BusNodeState>    buses;
    std::vector<int>             busOrder;
    std::vector<OutputNodeState> outs;

    float* masterL = nullptr;
    float* masterR = nullptr;

    float masterGainDb  = 0.0f;
    float limiterThresh = 0.0f;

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
