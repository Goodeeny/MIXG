// MIX.G — исполнение и освобождение шины. Внутренний модуль плана.
#pragma once

#include "plan/PlanNodes.h"
#include "plan/StripRun.h"

namespace mixg::detail {

void freeBus(BusNodeState& b) noexcept;

// Обработка шины. destL/destR — куда уходит main шины
// (мастер или вход другой шины); nullptr — никуда.
// soloAttn — приглушение от чужого соло (1.0 = без приглушения).
// Стрипам не передаётся соло шины: в традиционном микшере соло шины
// не соло-ит её содержимое автоматически — только сам выход группы.
void runBus(BusNodeState& b, float* destL, float* destR,
            float soloAttn, std::atomic<uint32_t>* mask, int frames,
            const MixTargets* sends = nullptr) noexcept;

} // namespace mixg::detail
