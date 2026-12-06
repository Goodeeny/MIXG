// MIX.G — исполнение и освобождение стрипа. Внутренний модуль плана.
#pragma once

#include "plan/PlanNodes.h"

namespace mixg {

// Адреса и уровни, которые планировщик передаёт стрипу на блок.
//
// mainL/mainR — ровно одна точка назначения main (мастер ИЛИ вход шины);
// destL/destR — входы шин назначения по плоскому индексу (nullptr = посыл
//               выключен); метка указателя на массив стрип не знает.
// soloAttn    — приглушение от чужого соло (1.0 = без приглушения).
// Планирующий код даёт RT готовый список указателей — RT не ищет узлы
// по индексам и не принимает решений о маршрутизации.
struct MixTargets {
    float* mainL = nullptr;
    float* mainR = nullptr;
    // Входы шин назначения по плоскому индексу (nullptr = посыл выключен).
    // destPan[b] — панорама ЭТОГО ПОСЫЛА (−1..+1). Действует только там,
    // где destMonо[b] == 0 (стерео-назначение). В моно — игнорируется.
    float* destL[kMaxSends]{};
    float* destR[kMaxSends]{};
    float  destPan[kMaxSends]{};
    // 1 — назначение моно (AUX моно): панорама посыла не применяется,
    // сумма идёт в destL (в destR его нет).
    uint8_t destMono[kMaxSends]{};
    float  soloAttn = 1.0f;
    // Частота дискретизации (для ballistics метра: спад в дБ/с).
    int    rate = 48000;
    // true — канал в заглушённой мьют-группе (глушит всю группу).
    bool   groupMuted = false;
};

namespace detail {

// Сброс/освобождение всех буферов стрипа (только control-поток).
void freeStrip(StripNodeState& s) noexcept;

// Обработка одного стрипа в RT-потоке.
//   input  — физический вход (моно)
//   targets — куда суммировать main и посылы
void runStrip(StripNodeState& s,
              const float* input,
              const float* inputR,
              const MixTargets& targets,
              int frames) noexcept;

} // namespace detail
} // namespace mixg
