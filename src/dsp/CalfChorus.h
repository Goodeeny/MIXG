// MIX.G — нативное ядро Calf Multi Chorus (chorus).
#pragma once

#include "dsp/Kernel.h"

namespace mixg::dsp {

namespace calfchorus {
enum Param {
    kDelay = 0, kDepth, kRate, kStereo, kVoices, kVphase, kAmount, kDryAmount,
    kFreq, kFreq2, kQ, kOverlap, kOn, kLevelIn, kLevelOut, kNumParams
};
}

const KernelDesc* calfChorusDesc();
}
