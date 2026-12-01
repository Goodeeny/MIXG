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
constexpr int kNumParams = 1;
} // namespace delayparam

const KernelDesc& delayDesc();

} // namespace mixg::dsp
