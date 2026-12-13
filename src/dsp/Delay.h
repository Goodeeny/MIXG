// MIX.G — native-ядро: стерео-задержка.
//
// Используется и как пользовательская вставка, и как основа PDC.
// Время задержки берётся из параметра и пересчитывается в сэмплы на блок;
// буфер фиксированного максимума выделяется в init (control-поток),
// process только пишет/читает кольцо.
#pragma once

#include "dsp/Kernel.h"

namespace mixg::dsp {

namespace delayparam {
constexpr int kTimeMs  = 0;
constexpr int kSync    = 1;  // 0/1 — от глобального темпа
constexpr int kDiv     = 2;  // 0..4 = 1/1,1/2,1/4,1/8,1/16
constexpr int kNumParams = 3;
} // namespace delayparam

const KernelDesc& delayDesc();

} // namespace mixg::dsp
