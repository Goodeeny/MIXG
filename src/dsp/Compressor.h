// MIX.G — native-ядро: компрессор (порог, ratio, attack, release, makeup, knee, hold).
// Перенос логики из livemixer (src/dsp/Compressor) на контракт KernelDesc.
//
// Модель (по мотивам LSP Compressor):
//   * Детектор: моно-сумма (L+R)*0.5 или внешний sidechain-ключ.
//   * Огибающая: атака/релиз по одному коэффициенту (exp), отдельно для роста
//     и спада; hold держит пик огибающей перед спадом.
//   * Soft-knee: в зоне |overDb| <= knee/2 работает квадратичная кривая
//     (жёсткий knee = классический «over × (1 − 1/Ratio)»).
//   * GR в дБ положительный (сколько давим), на выходе gain = 10^(-GR/20) * makeup.
//
// Параметры (совместимы с UI livemixer).
#pragma once

#include "dsp/Kernel.h"

namespace mixg::dsp {

namespace compparam {
constexpr int kThreshold = 0;
constexpr int kRatio     = 1;
constexpr int kAttack    = 2;
constexpr int kRelease   = 3;
constexpr int kMakeup    = 4;
constexpr int kKnee      = 5;
constexpr int kHold      = 6;
constexpr int kNumParams = 7;

// Индексы метро-выходов (read-only).
constexpr int kMeterGr   = 0;   // gain reduction, дБ (>= 0, сколько давим)
constexpr int kMeterEnv  = 1;   // огибающая входа, дБ
} // namespace compparam

const KernelDesc& compDesc();

} // namespace mixg::dsp
