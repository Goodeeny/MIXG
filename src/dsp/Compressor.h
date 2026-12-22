// MIX.G — native-ядро: компрессор.
//
// Модель следует LSP Compressor (dsp-units/dynamics/Compressor) — проверенная
// промышленная реализация — с детектором в духе Calf (пик / RMS).
//
// 1. Баллистика (LSP):
//      tau_a = 1 - exp( ln(1 - 1/sqrt2) / N_a ),   N_a = attack [мс] * sr / 1000
//      tau_r = то же для release.
//    За время attack огибающая проходит 1 - 1/sqrt2 (~29 % шага) — это
//    «время 70 %», а не классические 63 %.
//      d = s - e;
//      d >= 0  →  e += tau_a * d;  (и обновление пика/hold)
//      d <  0  →  hold ? --hold : e += tau_r * d;
//
// 2. Кривая — ДВА колена в лог-домене с эрмитовой интерполяцией (LSP):
//      knee_start = th * k,  knee_end = th / k      (k = sqrt(knee), отношение)
//    внутри колена — кубический Эрмит по ln(x),
//    снаружи — линейная зависимость с наклоном (1/ratio - 1).
//    Второе колено сейчас вырождено (downward-режим), но структура готова
//    к upward/boosting.
#pragma once

#include "dsp/Kernel.h"

namespace mixg::dsp {

namespace compparam {
constexpr int kThreshold = 0;   // дБ
constexpr int kRatio     = 1;   // :1
constexpr int kAttack    = 2;   // мс
constexpr int kRelease   = 3;   // мс
constexpr int kMakeup    = 4;   // дБ
constexpr int kKnee      = 5;   // дБ (0..24) → отношение
constexpr int kHold      = 6;   // мс
constexpr int kDetect    = 7;   // 0 = пик, 1 = RMS
constexpr int kDry       = 8;   // dry/wet: dry, дБ (-80 = выкл)
constexpr int kWet       = 9;   // dry/wet: wet, дБ (0 = unity)
constexpr int kNumParams = 10;

// Индексы метро-выходов (read-only).
constexpr int kMeterGr   = 0;   // gain reduction, дБ (>= 0, сколько давим)
constexpr int kMeterEnv  = 1;   // огибающая, дБ
constexpr int kMeterIn   = 2;   // уровень входа, дБ
constexpr int kMeterSc   = 3;   // уровень ключа (сайдчейна), дБ
constexpr int kMeterOut  = 4;   // уровень выхода, дБ
constexpr int kNumMeters = 5;
} // namespace compparam

const KernelDesc& compDesc();

} // namespace mixg::dsp
