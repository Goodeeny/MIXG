// MIX.G — native-ядро: 8 статических полос + 9-я динамическая (полоса с гейтом).
//
// Полная логика перенесена из livemixer (src/dsp/EQ8) на контракт KernelDesc:
//   * RBJ-биквады (peak / low & high shelf / HP / LP / notch / all-pass);
//   * HP/LP с крутизной 12/24/36 dB/oct (order 0/1/2 — каскад биквадов Butterworth);
//   * пропуск «пустых» полос с прокачкой z-состояния (без ступеньки при возврате);
//   * сброс состояния полосы при смене типа/включении (без щелчка);
//   * динамическая полоса как ПАРАЛЛЕЛЬНЫЙ band-gain:
//       band   = band-pass(freq, Q)
//       gainDb = D_GAIN + GR
//       out    = x + band * (10^(gainDb/20) − 1)
//     Динамика меняет только усиление полосы; вне полосы сигнал не тронут.
//   * огибающая attack → hold → release, превышение × (1 − 1/Ratio), предел Range;
//   * sidechain: внешний ключ с BP/LP/HP-фильтром, либо «что слышно в полосе».
//
// Идентификаторы параметров (совместимы с UI livemixer):
//   8 полос: id = band*6 + {freq, gain, q, type, enabled, order}   -> 0..47
//   динамика: id = 48 + {freq, gain, q, enabled, thr, ratio, atk,
//                         rel, range, mode, hold}                  -> 48..58
//   метры (read-only): GR динамической полосы.
#pragma once

#include "dsp/Kernel.h"

namespace mixg::dsp {

// Идентификаторы параметров (для UI и API).
namespace eq8param {
constexpr int kBands       = 8;
constexpr int kStride      = 6;
constexpr int kDynBase     = kBands * kStride;   // 48
// Диапазон усиления полос (статика и динамическая): ±24 дБ.
constexpr float kGainMaxDb = 24.f;
constexpr int kNumParams   = kDynBase + 12;      // 60 (0..59); 59 = dType (после
                                                 // исходных 11 — id сохранены)

enum BandField { kFreq = 0, kGain, kQ, kType, kEnabled, kOrder };
enum DynField  { kDFreq = 0, kDGain, kDQ, kDEnabled, kDThr, kDRatio,
                 kDAtk, kDRel, kDRange, kDMode, kDHold, kDType };
enum DynType   { kDBell = 0, kDShelfLow, kDShelfHigh, kDHighPass, kDLowPass, kDNotch };
enum BandType  { kTPeak = 0, kTLowShelf, kTHighShelf, kTHighPass, kTLowPass, kTNotch, kTAllPass };

// Индекс метра (для meter()).
constexpr int kMeterGr = 0;   // gain reduction динамической полосы, дБ (<= 0)
} // namespace eq8param

const KernelDesc& eq8Desc();

} // namespace mixg::dsp
