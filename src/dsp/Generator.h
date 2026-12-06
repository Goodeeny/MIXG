// MIX.G — native-ядро: генератор сигналов.
//
// Источники:
//   * белый шум (white);
//   * розовый шум (pink, фильтр Пола Келлета, −3 дБ/октава);
//   * 4 синусоиды (sine1..sine4) — каждая со своей частотой.
//
// У каждого источника: вкл/выкл + уровень (слайдер громкости).
// Выход — сумма всех включённых источников, добавленная к входному сигналу
// (как insert-генератор: чтобы можно было подмешивать тон к каналу).
//
// Параметры (16): для каждого из 6 источников [on, level], у синусоид ещё freq.
#pragma once

#include "dsp/Kernel.h"

namespace mixg::dsp {

namespace genparam {
// Индексы параметров — по порядку в дескрипторе.
constexpr int kWhiteOn    = 0;
constexpr int kWhiteLevel = 1;
constexpr int kPinkOn     = 2;
constexpr int kPinkLevel  = 3;
constexpr int kSineBase   = 4;    // sine1: freq, on, level → +0,+1,+2
constexpr int kSineStride = 3;    // три параметра на синусоиду
constexpr int kNumSines   = 4;
constexpr int kNumParams  = kSineBase + kSineStride * kNumSines;   // 4 + 12 = 16
} // namespace genparam

const KernelDesc& genDesc();

} // namespace mixg::dsp
