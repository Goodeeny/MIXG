// MIX.G — native-ядро: LSP Graphic Equalizer x32.
//
// Реализация поверх ::lsp::dspu::Equalizer (IIR): 32 фиксированные
// пиковые полосы на ISO-частотах (1/3 октавы), регулируется только GAIN
// каждой полосы. Частоты и Q зашиты (графический эквалайзер), поэтому
// параметров немного: 32 гейна + input_gain/output_gain/dry/wet.
//
// UI получает АЧХ через plot() (kind=0, freq-response) — тот же Equalizer.
//
// Только при MIXG_HAVE_LSP_DSP.
#pragma once

#include "dsp/Kernel.h"

namespace mixg::dsp {

namespace lspgeqparam {
constexpr int kBands = 32;
constexpr int kNumBandParams = kBands;            // по одному гейну на полосу
constexpr int kInputGain  = kNumBandParams + 0;
constexpr int kOutputGain = kNumBandParams + 1;
constexpr int kDry        = kNumBandParams + 2;
constexpr int kWet        = kNumBandParams + 3;
constexpr int kNumParams  = kNumBandParams + 4;

constexpr int kMeterGain = 0;   // уровень выхода, dB
} // namespace lspgeqparam

const KernelDesc* lspGraphicEqDesc();

} // namespace mixg::dsp
