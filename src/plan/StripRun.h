// MIX.G — исполнение и освобождение стрипа. Внутренний модуль плана.
#pragma once

#include "plan/PlanNodes.h"

namespace mixg::detail {

// Сброс/освобождение всех буферов стрипа (только control-поток).
void freeStrip(StripNodeState& s) noexcept;

// Обработка одного стрипа в RT-потоке.
void runStrip(StripNodeState& s,
              const float* input,
              float* masterL, float* masterR,
              int frames) noexcept;

} // namespace mixg::detail
