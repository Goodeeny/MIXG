// MIX.G — native-ядро: Dragonfly Room Reverb (порт DSP.cpp).
// earlyref + progenitor2 (freeverb), входные HPF/LPF. GPL-3+.
#pragma once
#include "dsp/Kernel.h"

namespace mixg::dsp {
namespace dfroom {
enum Param {
    kDry = 0, kEarly, kEarlySend, kLate, kSize, kWidth, kPredelay, kDecay,
    kDiffuse, kSpin, kWander, kInHighCut, kEarlyDamp, kLateDamp, kBoost,
    kBoostLPF, kInLowCut, kNumParams
};
}
const KernelDesc* dfRoomDesc();
}
