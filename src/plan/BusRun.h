// MIX.G — исполнение и освобождение шины. Внутренний модуль плана.
#pragma once

#include "plan/PlanNodes.h"

namespace mixg::detail {

void freeBus(BusNodeState& b) noexcept;

// Обработка шины. destL/destR — куда уходит main шины
// (мастер или вход другой шины); nullptr — никуда.
void runBus(BusNodeState& b, float* destL, float* destR, int frames) noexcept;

} // namespace mixg::detail
