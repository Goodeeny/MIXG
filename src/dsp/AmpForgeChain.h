// MIX.G — нативное ядро AmpForge (полная перекроенная педалборд-цепочка).
//
// Порт DSP из AmpForge (github.com/Loursy/ampforge, GPL-3.0+): header-only
// core/*.hpp (Amp/Cabinet(IR)/NAM + 17 педалей, EffectChain) + NAM-ядро
// (NeuralAmpModelerCore, MIT). Загружаем IR/NAM с control-стороны через
// KernelDesc.loadFile (double-buffer hot-swap внутри NamBlock/CabinetBlock).
#pragma once

#include "dsp/Kernel.h"

namespace mixg::dsp {
const KernelDesc* ampForgeChainDesc();

// kind для loadFile/fileInfo
enum AmpForgeFile { kAmpForgeIR = 0, kAmpForgeNam = 1 };
}
