// MIX.G — native-ядро: Dragonfly Early Reflections (порт DSP.cpp). GPL-3+.
#pragma once
#include "dsp/Kernel.h"
namespace mixg::dsp {
namespace dfearly {
enum Param { kDry = 0, kWet, kProgram, kSize, kWidth, kLowCut, kHighCut, kNumParams };
}
const KernelDesc* dfEarlyDesc();
}
