// MIX.G — native-ядро: LSP Parametric Equalizer x16.
//
// Реализация поверх НАСТОЯЩЕГО ::lsp::dspu::Equalizer из lsp-dsp-units:
// 16 программируемых полос (IIR-биквады, режим EQM_IIR). Тип каждой полосы —
// из filter_type_t (APO peaking/shelf, резонанс, notch, LP/HP и т.п.).
// UI получает кривую АЧХ через плагин-график (plot kind=0, freq-response),
// которую считает тот же Equalizer::freq_chart().
//
// Параметры: сначала блок на полосу (type, freq, gain, quality), затем
// глобальные (input_gain, output_gain, dry, wet, mode).
//
// Только при MIXG_HAVE_LSP_DSP.
#pragma once

#include "dsp/Kernel.h"

namespace mixg::dsp {

namespace lspeqparam {
constexpr int kBands = 16;
// Поля одной полосы.
constexpr int kBandFields = 4;   // type, freq, gain, quality
// Индекс поля полосы b, field f (0..3).
constexpr int band(int b, int f) { return b * kBandFields + f; }

constexpr int kNumBandParams = kBands * kBandFields;   // 64
// Глобальные параметры (после полос).
constexpr int kInputGain  = kNumBandParams + 0;
constexpr int kOutputGain = kNumBandParams + 1;
constexpr int kDry        = kNumBandParams + 2;
constexpr int kWet        = kNumBandParams + 3;
constexpr int kNumParams  = kNumBandParams + 4;

// Поля полосы (смещения внутри kBandFields).
enum BandField { BF_TYPE = 0, BF_FREQ = 1, BF_GAIN = 2, BF_Q = 3 };

constexpr int kMeterGain = 0;   // общий уровень, dB (не GR — просто passthrough)
} // namespace lspeqparam

const KernelDesc* lspEqDesc();

} // namespace mixg::dsp
