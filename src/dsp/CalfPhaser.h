// MIX.G — нативное ядро Calf Phaser.
#pragma once

#include "dsp/Kernel.h"

namespace mixg::dsp {

namespace calfphaser {
enum Param {
    kFreq = 0, kDepth, kRate, kFb, kStages, kStereo, kReset, kAmount, kDryAmount,
    kOn, kLevelIn, kLevelOut, kNumParams
};
}

const KernelDesc* calfPhaserDesc();
}
