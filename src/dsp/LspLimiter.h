// MIX.G — native-ядро: LSP Limiter (встроенная копия lsp-dsp-units).
//
// Использует ::lsp::dspu::Limiter (реальный DSP LSP, режим ALR доступен).
// Параметры в реальных единицах (dB, ms). Lookahead даёт задержку — ядро
// честно заявляет её в latency() (PDC выравнивает дорожки).
//
// Только при MIXG_HAVE_LSP_DSP; иначе lspLimiterDesc()=nullptr.
#pragma once

#include "dsp/Kernel.h"

namespace mixg::dsp {

namespace lsplimparam {
constexpr int kThreshold  = 0;   // dB -48..0
constexpr int kKneeDb     = 1;   // dB -12..12
constexpr int kAttackMs   = 2;   // 0..1000
constexpr int kReleaseMs  = 3;   // 0..5000
constexpr int kLookaheadMs= 4;   // 0..20
constexpr int kAlr        = 5;   // 0/1 automatic level regulation
constexpr int kAlrAttackMs= 6;   // 0..1000
constexpr int kAlrReleaseMs=7;   // 0..5000
constexpr int kInputGain  = 8;   // dB -80..60
constexpr int kOutputGain = 9;   // dB -80..60
constexpr int kNumParams  = 10;

constexpr int kMeterGr = 0;   // gain reduction, dB
} // namespace lsplimparam

const KernelDesc* lspLimiterDesc();

} // namespace mixg::dsp
