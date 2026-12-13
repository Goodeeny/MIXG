// MIX.G — native-ядро: стерео-задержка/эхо (эффект, не PDC).
//
// База — Calf Vintage Delay (Krzysztof Foltman): две независимые линии
// задержки с четырьмя режимами микса, дающими разное стерео-поведение:
//
//   STEREO   — L→L, R→R (обычное стерео-эхо);
//   PINGPONG — эхо «прыгает» между каналами (L→R→L→R…);
//   LR / RL  — кросс-фид в одну сторону (ассимметричное стерео).
//
// Плюс: обратная связь с затуханием (tape-style lowpass в петле), dry/wet,
// стерео-ширина, и дробная задержка (линейная интерполяция) — без
// оверсэмплинга, поэтому задержка = время delay + 0 прочего.
//
// Параметры:
//   time      — время задержки (мс, 1..2000);
//   feedback  — глубина обратной связи (0..0.95);
//   mix       — dry/wet (0..1);
//   mode      — 0 stereo / 1 ping-pong / 2 LR / 3 RL;
//   damp      — демпфирование ВЧ в петле (0..1);
//   width     — стерео-ширина выхода (0..1);
//
// Без аллокаций/lock/syscall в process.
#pragma once

#include "dsp/Kernel.h"

namespace mixg::dsp {

namespace delayfxparam {
constexpr int kTime     = 0;   // ms
constexpr int kFeedback = 1;   // 0..0.95
constexpr int kMix      = 2;   // 0..1
constexpr int kMode     = 3;   // 0 stereo / 1 pingpong / 2 LR / 3 RL
constexpr int kDamp     = 4;   // 0..1
constexpr int kWidth    = 5;   // 0..1
constexpr int kSync     = 6;   // 0/1 — синхронизация с глобальным темпом (tap-tempo)
constexpr int kDiv      = 7;   // 0..4 = 1/1, 1/2, 1/4, 1/8, 1/16
constexpr int kNumParams = 8;
} // namespace delayfxparam

const KernelDesc& delayFxDesc();

} // namespace mixg::dsp
