// MIX.G — исполнение и освобождение шины. Внутренний модуль плана.
#pragma once

#include "plan/PlanNodes.h"

namespace mixg::detail {

void freeBus(BusNodeState& b) noexcept;

// Обработка шины; результат суммируется в мастер, если включено.
void runBus(BusNodeState& b, float* masterL, float* masterR, int frames) noexcept;

} // namespace mixg::detail
