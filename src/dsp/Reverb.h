// MIX.G — native-ядро: алгоритмический ревербератор.
//
// Основа — Calf Reverb (Krzysztof Foltman), одна из лучших открытых
// реализаций по соотношению «качество/задержка»: нет оверсэмплинга, нет
// FFT — только кольцевые линии задержки, поэтому задержка = пре-дилей
// (по умолчанию 0) и стоимость линейна по сэмплам.
//
// Архитектура (на канал):
//   6 последовательных allpass-comb звеньев с разными простыми временами,
//   перекрёстная связь L↔R (правый «выстреливает» в левый и наоборот, что
//   даёт стерео-расширение), модуляция времен задержки одним синус-LFO
//   (убирает «звон» когерентных отражений), демпфирующий one-pole в
//   обратной связи (ВЧ затухают быстрее, как в реальном помещении).
//
// Параметры:
//   size      — размер помещения (масштаб времени реверберации, 0..1);
//   decay     — время затухания (сек);
//   damping   — демпфирование ВЧ (0..1);
//   predelay  — пре-дилей (мс);
//   width     — стерео-ширина (0 = моно, 1 = полное стерео);
//   mix       — баланс dry/wet (0 = только сухой, 1 = только реверб);
//   type      — характер (0..3): room/hall/plate/small.
//
// Без аллокаций/lock/syscall в process: все буферы выделены в init.
#pragma once

#include "dsp/Kernel.h"

namespace mixg::dsp {

namespace rvparam {
constexpr int kSize     = 0;   // 0..1 — масштаб времени (влияет на длину линий)
constexpr int kDecay    = 1;   // 0.2..20 с — время затухания
constexpr int kDamping  = 2;   // 0..1 — демпфирование ВЧ
constexpr int kPredelay = 3;   // 0..200 мс
constexpr int kWidth    = 4;   // 0..1 — стерео-ширина
constexpr int kMix      = 5;   // 0..1 — dry/wet
constexpr int kType     = 6;   // 0..3 — room/hall/plate/small
constexpr int kNumParams = 7;

constexpr int kMeterWet = 0;   // уровень wet-выхода, дБ
} // namespace rvparam

const KernelDesc& reverbDesc();

} // namespace mixg::dsp
