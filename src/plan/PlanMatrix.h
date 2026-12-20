// MIX.G — размеры выходной матрицы.
// Выходная точка — матрица источников: master L/R + сабгруппы + AUX.
// AUX уходят на мониторы через свои выходы, независимо от master.
#pragma once

#include "core/Types.h"

namespace mixg {

// Выходная матрица: master L/R (2) + сабгруппы L/R + AUX L/R + моно-мастер.
// У сабгрупп и AUX — по ДВА слота (L и R): стерео-AUX/шина патчится на пару
// физических выходов (L → OUT n, R → OUT n+1), а моно-AUX — только на L.
// У моно-источника слот R просто пустой (в него никто не ставит кросс).
constexpr int kMaxOutSrc = 2 + 2 * kMaxBuses + 2 * kMaxAuxes + 1;

// Индекс источника в OutputModel::enabled / OutputNodeState::enable[].
inline constexpr int outSrcMasterL(int) noexcept { return 0; }
inline constexpr int outSrcMasterR(int) noexcept { return 1; }
inline constexpr int outSrcBusL(int b)   noexcept { return 2 + 2 * b; }
inline constexpr int outSrcBusR(int b)   noexcept { return 2 + 2 * b + 1; }
// Сумма шины (L+R)/2 — для патча «стерео-шина в ОДИН моно-выход» (старое поведение).
inline constexpr int outSrcBus(int b)    noexcept { return 2 + 2 * b; }
inline constexpr int outSrcAuxL(int a)   noexcept { return 2 + 2 * kMaxBuses + 2 * a; }
inline constexpr int outSrcAuxR(int a)   noexcept { return 2 + 2 * kMaxBuses + 2 * a + 1; }
// Сумма AUX (L+R)/2 — для патча стерео-AUX в ОДИН моно-выход.
inline constexpr int outSrcAux(int a)    noexcept { return 2 + 2 * kMaxBuses + 2 * a; }
// Моно-мастер (Main M/C, как в X32): сумма/разность L/R или выкл.
inline constexpr int outSrcMonoMaster(int) noexcept { return 2 + 2 * kMaxBuses + 2 * kMaxAuxes; }

} // namespace mixg
