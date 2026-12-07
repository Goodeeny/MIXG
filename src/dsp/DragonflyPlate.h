// MIX.G — native-ядро: Dragonfly Plate Reverb (порт DSP.cpp). GPL-3+.
#pragma once
#include "dsp/Kernel.h"
namespace mixg::dsp {
namespace dfplate {
enum Param {
    kDry = 0, kWet, kAlgorithm, kWidth, kPredelay, kDecay, kLowCut, kHighCut, kDamp, kNumParams
};
}
const KernelDesc* dfPlateDesc();
}
