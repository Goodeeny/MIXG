// MIX.G — native-ядро: LSP Multiband Compressor (3 полосы).
//
// Реализация поверх lsp-dsp-units: utilise::Crossover (Linkwitz-Riley
// разбиение на 3 полосы) + dynamics::Compressor на каждую полосу
// (как в LSP Multiband Compressor). Полосы сжимаются независимо, затем
// Crossover суммирует их обратно.
//
// Параметры: 2 частоты раздела + на полосу (threshold, ratio, attack,
// release, makeup) + глобальные input/output/dry/wet.
#pragma once

#include "dsp/Kernel.h"

namespace mixg::dsp {

namespace lspmbparam {
constexpr int kBands = 3;
// поля полосы
constexpr int kBandFields = 5;   // thr, ratio, attack(ms), release(ms), makeup(dB)
constexpr int band(int b, int f) { return b * kBandFields + f; }
constexpr int kNumBandParams = kBands * kBandFields;   // 15

constexpr int kXoverLow  = kNumBandParams + 0;   // split low/mid, Hz
constexpr int kXoverHigh = kNumBandParams + 1;   // split mid/high, Hz
constexpr int kInputGain = kNumBandParams + 2;
constexpr int kOutputGain= kNumBandParams + 3;
constexpr int kDry       = kNumBandParams + 4;
constexpr int kWet       = kNumBandParams + 5;
constexpr int kSidechain = kNumBandParams + 6;   // 0=внутренний дет., 1=внешний (sc)
constexpr int kNumParams = kNumBandParams + 7;

enum BandField { BF_THR = 0, BF_RATIO = 1, BF_ATK = 2, BF_REL = 3, BF_MAKEUP = 4 };

constexpr int kMeterGr0 = 0;   // GR полосы 0..2, dB (<=0)
} // namespace lspmbparam

const KernelDesc* lspMbCompDesc();

} // namespace mixg::dsp
