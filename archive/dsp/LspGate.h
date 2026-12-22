// MIX.G — native-ядро: LSP Gate (встроенная копия DSP из lsp-dsp-units).
//
// Использует НАСТОЯЩИЙ ::lsp::dspu::Gate (статически слит в движок), поэтому
// поведение и метры совпадают с плагином LSP Gate. Контракт параметров
// повторяет LSP (нормализованные значения 0..1 для времени/частот, как в
// оригинале) — UI можно повторить близко к LSP.
//
// Параметры (индексы фиксированы):
//   curve_threshold, curve_zone, hyst_threshold, hyst_zone, reduction,
//   attack, release, hold, makeup, input_gain, output_gain,
//   sidechain_mode, sidechain_preamp, sidechain_reactivity, sidechain_lookahead,
//   lp_mode, lp_freq, hp_mode, hp_freq, dry, wet.
//
// Только при MIXG_HAVE_LSP_DSP; иначе дескриптор не регистрируется.
#pragma once

#include "dsp/Kernel.h"

namespace mixg::dsp {

namespace lspgateparam {
constexpr int kThreshold   = 0;   // curve threshold, dB -60..0
constexpr int kZone        = 1;   // curve zone, dB -60..0
constexpr int kHystThresh  = 2;   // hysteresis threshold, dB -60..0
constexpr int kHystZone    = 3;   // hysteresis zone, dB -60..0
constexpr int kReduction   = 4;   // dB -72..72
constexpr int kAttack      = 5;   // 0..1 (норм.)
constexpr int kRelease     = 6;   // 0..1 (норм.)
constexpr int kHold        = 7;   // 0..1 (норм.)
constexpr int kMakeup      = 8;   // dB -60..60
constexpr int kInputGain   = 9;   // dB -80..60
constexpr int kOutputGain  = 10;  // dB -80..60
constexpr int kScMode      = 11;  // 0..1
constexpr int kScPreamp    = 12;  // dB -80..40
constexpr int kScReact     = 13;  // 0..1
constexpr int kScLookahead = 14;  // 0..1
constexpr int kLpMode      = 15;  // 0..1
constexpr int kLpFreq      = 16;  // 0..1
constexpr int kHpMode      = 17;  // 0..1
constexpr int kHpFreq      = 18;  // 0..1
constexpr int kDry         = 19;  // dB -80..20
constexpr int kWet         = 20;  // dB -80..20
constexpr int kNumParams   = 21;

constexpr int kMeterGr   = 0;   // gain reduction, dB
constexpr int kMeterEnv  = 1;   // envelope, dB
constexpr int kMeterOpen = 2;   // 1 = open
} // namespace lspgateparam

// nullptr, если LSP недоступен в сборке.
const KernelDesc* lspGateDesc();

} // namespace mixg::dsp
