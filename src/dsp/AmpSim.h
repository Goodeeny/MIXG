// MIX.G — native-ядро: симулятор усилителя для гитары/баса (порт AmpBlock из Bass.G).
//
// Тракт (как в AmpBlock.hpp):
//   1) Drive: усиление входа → мягкое насыщение. Два режима:
//        0 — tanh (асимметричный tanh: отрицательная полуволна мягче — чётные гармоники);
//        1..4 — табличная модель лампы (12AX7 / 6L6CG / EL34 / 6V6, guitarix-таблицы)
//               с катодно-анодной ООС по напряжению анода (Ranode).
//   2) Тон-стек: Bass (low shelf) → Mid (peak) → Treble (high shelf) → Presence (high shelf).
//   3) Volume — выходной уровень.
//
// Amp Type (voice): 4 пресета частот/добротностей тон-стека + «trim» по Drive +
// асимметрия. Для MIX.G — гитарные (Modern/Vintage/Crunch/Hi-Gain) и басовые
// (Bass Clean / Bass Vintage / Bass Tube / Bass Fuzz) наборы.
#pragma once

#include "dsp/Kernel.h"

namespace mixg::dsp {

namespace ampsimparam {
constexpr int kAmpType  = 0;   // 0..7 (4 гитарных + 4 басовых пресета)
constexpr int kDrive    = 1;   // дБ (0..36)
constexpr int kBass     = 2;   // дБ (-18..18)
constexpr int kMid      = 3;   // дБ (-18..18)
constexpr int kTreble   = 4;   // дБ (-18..18)
constexpr int kPresence = 5;   // дБ (0..18, boost-only как на реальном усилителе)
constexpr int kVolume   = 6;   // дБ (-36..12)
constexpr int kValve    = 7;   // 0 = tanh, 1 = 12AX7, 2 = 6L6, 3 = EL34, 4 = 6V6
constexpr int kDry      = 8;   // dry/wet: dry, дБ (-80 = выкл)
constexpr int kWet      = 9;   // dry/wet: wet, дБ (0 = unity)
constexpr int kNumParams = 10;

// Индексы метро-выходов (read-only): уровень входа/выхода слота в дБ.
constexpr int kMeterIn   = 0;
constexpr int kMeterOut  = 1;
constexpr int kNumMeters = 2;
} // namespace ampsimparam

const KernelDesc& ampSimDesc();

} // namespace mixg::dsp
