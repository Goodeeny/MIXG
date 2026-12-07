// MIX.G — native-ядро: LSP Compressor (встроенная копия lsp-dsp-units).
//
// Использует ::lsp::dspu::Compressor (реальный DSP LSP). Параметры в реальных
// единицах LSP (dB, ms, ratio 1..100, knee dB) — совпадают с диапазонами
// compressor_metadata, поэтому UI можно повторить близко к оригиналу.
//
// Только при MIXG_HAVE_LSP_DSP; иначе lspCompDesc()=nullptr.
#pragma once

#include "dsp/Kernel.h"

namespace mixg::dsp {

namespace lspcompparam {
constexpr int kAttackThr  = 0;   // dB -60..0
constexpr int kReleaseThr = 1;   // dB -80..0
constexpr int kAttackMs   = 2;   // 0..2000
constexpr int kReleaseMs  = 3;   // 0..5000
constexpr int kHoldMs     = 4;   // 0..1000
constexpr int kRatio      = 5;   // 1..100
constexpr int kKneeDb     = 6;   // -24..0
constexpr int kMakeupDb   = 7;   // -60..60
constexpr int kBoostThr   = 8;   // -120..-60
constexpr int kBoostAmt   = 9;   // -72..72
constexpr int kMode       = 10;  // 0 downward,1 upward,2 boosting
constexpr int kInputGain  = 11;  // dB -80..60
constexpr int kOutputGain = 12;  // dB -80..60
constexpr int kDry        = 13;  // dB -80..20
constexpr int kWet        = 14;  // dB -80..20
constexpr int kNumParams  = 15;

constexpr int kMeterGr  = 0;   // gain reduction, dB
constexpr int kMeterEnv = 1;   // envelope, dB
} // namespace lspcompparam

const KernelDesc* lspCompDesc();

} // namespace mixg::dsp
