// MIX.G — native-ядро: Dragonfly Hall Reverb (встроенная версия DSP).
//
// Порт плагина Dragonfly Hall Reverb (GPL-3, Michael Willis / Rob van den Berg),
// построенного на freeverb (Teru Kamogashira): early reflections + late reverb.
// Логика run() и параметры — 1:1 из plugins/dragonfly-hall-reverb/DSP.cpp.
//
// Параметры (индексы совпадают с оригиналом):
//   dry, early, late, size, width, predelay, diffuse, low_cut, low_xover,
//   low_mult, high_cut, high_xover, high_mult, spin, wander, decay,
//   early_send, modulation.
//
// Стерео-эффект: ранние отражения и хвост обрабатываются по L/R независимо
// внутри earlyref/zrev2 — поэтому обрабатываем реальный стерео-буфер.
#pragma once

#include "dsp/Kernel.h"

namespace mixg::dsp {

namespace dfhall {
enum Param {
    kDry = 0, kEarly, kLate, kSize, kWidth, kPredelay, kDiffuse,
    kLowCut, kLowXover, kLowMult, kHighCut, kHighXover, kHighMult,
    kSpin, kWander, kDecay, kEarlySend, kModulation,
    kNumParams
};
} // namespace dfhall

const KernelDesc* dfHallDesc();

} // namespace mixg::dsp
