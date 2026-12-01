// MIX.G — исполнение и освобождение стрипа. Внутренний модуль плана.
#pragma once

#include "plan/PlanNodes.h"

namespace mixg {

// Адреса и уровни, которые планировщик передаёт стрипу на блок.
//
// mainL/mainR — ровно одна точка назначения main (мастер ИЛИ вход группы);
// busL/busR   — входы шин для посылов (nullptr = этот посыл выключен);
// soloAttn    — приглушение от чужого соло (1.0 = без приглушения).
// Планирующий код даёт RT готовый список указателей — RT не ищет узлы
// по индексам и не принимает решений о маршрутизации.
struct MixTargets {
    float* mainL = nullptr;
    float* mainR = nullptr;
    float* busL[kMaxBuses]{};
    float* busR[kMaxBuses]{};
    float  soloAttn = 1.0f;
};

namespace detail {

// Сброс/освобождение всех буферов стрипа (только control-поток).
void freeStrip(StripNodeState& s) noexcept;

// Обработка одного стрипа в RT-потоке.
//   input  — физический вход (моно)
//   targets — куда суммировать main и посылы
void runStrip(StripNodeState& s,
              const float* input,
              const MixTargets& targets,
              int frames) noexcept;

} // namespace detail
} // namespace mixg
