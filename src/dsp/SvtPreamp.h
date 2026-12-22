// MIX.G — native-ядро: басовый преамп Ampeg SVT (порт SvtPreampBlock из Bass.G).
//
// Тракт (как SvtPreampBlock.hpp):
//   1) Тон-стек Ampeg (3-й порядок IIR, дословный порт guitarix tonestack.dsp):
//      R1=250k R2=1M R3=25k R4=32k C1=470pF C2=22nF C3=22nF;
//      Bass/Mid/Treble 0..1 (центр 0.5 = 0 дБ, диапазон -18..+18 дБ).
//   2) Ламповый каскад — guitarix tubestageF на табличной модели 12AX7
//      (ValveTables.h) с анодно-катодной ООС (два независимых состояния L/R).
//   3) Кабинетный срез LP 4.5 кГц (Q 0.707) и выходной уровень.
#pragma once

#include "dsp/Kernel.h"

namespace mixg::dsp {

namespace svtparam {
constexpr int kBass    = 0;   // дБ (-18..18)
constexpr int kMid     = 1;   // дБ (-18..18)
constexpr int kTreble  = 2;   // дБ (-18..18)
constexpr int kMidFreq = 3;   // 0..2 (фиксированный индуктор в Ampeg-стеке; для совместимости)
constexpr int kDrive   = 4;   // 0..1
constexpr int kVolume  = 5;   // дБ (-36..12)
constexpr int kNumParams = 6;
} // namespace svtparam

const KernelDesc& svtPreampDesc();

} // namespace mixg::dsp
