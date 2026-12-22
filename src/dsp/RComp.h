// MIX.G — native-ядро: компрессор R_COMPRESSOR (RMS-детектор + knee).
//
//   * Детектор: фильтр входа LP → HP (RBJ biquad), затем RMS-окно
//     (скользящее среднее x², длина = rms_size) → sqrt → linked max по каналам.
//   * Кривая: T = threshold_lin, knee_lin = 10^(knee_dB/20) (cap 16):
//       x <= T           → 1
//       x >= T*knee      → (T/x)^slope
//       в колене         → 2 ветки по legacy (param11):
//         A (weird):  knee^(-d*slope)
//         B (classic): (1 + d*(knee-1))^(-slope)
//   * Сглаживание gain: coef = (g < prev) ? aCoef : rCoef; prev = g + (prev-g)*coef.
//   * Pre-comp: look-ahead — детектор видит ВХОД, а аудио (L/R) идёт через кольцо
//     на pre_comp_ms → GR начинается раньше, чем сигнал дойдёт до выхода.
//     Задержка пути = preSamples → отдаётся в ПДС (latency()).
//   * Auto release: rCoef = 10^((0.5 - 150/GR_dB)/20) при GR>0.
//   * Dry/Wet: out = wet * in*gain*makeup + dry * in; limiter (clamp ±1).
//
// Параметры ядра (в порядке rcompparam):
//   0 threshold (dB, -60..+24)
//   1 ratio (:1, 1..100)
//   2 attack (ms, 0.1..500)
//   3 release (ms, 1..5000)
//   4 pre_comp (ms, 0..250)
//   5 knee (dB, 0..24)
//   6 rms_size (ms, 1..1000)
//   7 lowpass (Hz, 0..20000; 20000 = off)
//   8 hipass (Hz, 0..20000; 0 = off)
//   9 auto_makeup (0/1)
//  10 auto_release (0/1)
//  11 legacy (0..1, ветка knee: <0.25 — A)
//  12 make_up (dB, 0..24 — ручной makeup, если auto_makeup выкл)
//  13 dry (dB, -80..+6)
//  14 wet (dB, -80..+6)
//  15 limiter (0/1)
#pragma once

#include "dsp/Kernel.h"

namespace mixg::dsp {

namespace rcompparam {
constexpr int kThreshold   = 0;
constexpr int kRatio       = 1;
constexpr int kAttack      = 2;
constexpr int kRelease     = 3;
constexpr int kPreComp     = 4;
constexpr int kKnee        = 5;
constexpr int kRmsSize     = 6;
constexpr int kLowpass     = 7;
constexpr int kHipass      = 8;
constexpr int kAutoMakeup  = 9;
constexpr int kAutoRelease = 10;
constexpr int kLegacy      = 11;
constexpr int kMakeup      = 12;
constexpr int kDry         = 13;
constexpr int kWet         = 14;
constexpr int kLimiter     = 15;
constexpr int kNumParams   = 16;

// Метры (порядок как у comp/gate: GR, env, in, sc, out).
constexpr int kMeterGr   = 0;   // gain reduction, дБ (>= 0)
constexpr int kMeterEnv  = 1;   // огибающая, дБ
constexpr int kMeterIn   = 2;   // уровень входа, дБ
constexpr int kMeterSc   = 3;   // уровень ключа (сайдчейна), дБ
constexpr int kMeterOut  = 4;   // уровень выхода, дБ
constexpr int kNumMeters = 5;
} // namespace rcompparam

const KernelDesc& rcompDesc();

} // namespace mixg::dsp
