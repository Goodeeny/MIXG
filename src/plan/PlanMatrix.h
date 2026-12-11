// MIX.G — размеры выходной матрицы.
// Выходная точка — матрица источников: master L/R + сабгруппы + AUX.
// AUX уходят на мониторы через свои выходы, независимо от master.
#pragma once

#include "core/Types.h"

namespace mixg {

constexpr int kMaxOutSrc = 2 + kMaxBuses + kMaxAuxes + 1;  // +1: моно-мастер (Main M/C)

// Индекс источника в OutputModel::enabled / OutputNodeState::enable[].
inline constexpr int outSrcMasterL(int) noexcept { return 0; }
inline constexpr int outSrcMasterR(int) noexcept { return 1; }
inline constexpr int outSrcBus(int b)        noexcept { return 2 + b; }
inline constexpr int outSrcAux(int a)        noexcept { return 2 + kMaxBuses + a; }
// Моно-мастер (Main M/C, как в X32): сумма/разность L/R или выкл.
inline constexpr int outSrcMonoMaster(int)   noexcept { return 2 + kMaxBuses + kMaxAuxes; }

} // namespace mixg
