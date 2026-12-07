// MIX.G — native-ядро: LSP De-esser (динамическая обработка ВЧ-полосы).
//
// Идея (как у de-esser LSP/Calf): выделить ВЧ-полосу (Butterworth HPF),
// сжать её детектором (Compressor), вернуть к НЧ-составляющей. Подавляет
// шипящие/свистящие, не трогая низ и середину.
#pragma once
#include "dsp/Kernel.h"
namespace mixg::dsp {
namespace lspdeess {
enum Param {
    kFreq = 0, kThreshold, kRatio, kAttack, kRelease, kRange, kInput, kOutput, kMix, kNumParams
};
}
const KernelDesc* lspDeEsserDesc();
}
