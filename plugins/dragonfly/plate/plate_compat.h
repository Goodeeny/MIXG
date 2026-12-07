// MIX.G — shim для исходников Dragonfly Plate Reverb (DSP.cpp/DSP.hpp).
// Заменяет DPF-заголовки: даёт d_isNotEqual, ScopedDenormalDisable и
// перечисление параметров/пресеты (без Artwork/Plugin).
#pragma once

#include <stdint.h>
#include <cmath>

// --- DPF-ish утилиты ---
static inline bool d_isNotEqual(float a, float b) { return std::fabs(a - b) > 1e-6f; }

struct ScopedDenormalDisable {
    ScopedDenormalDisable() {}
    ~ScopedDenormalDisable() {}
};

// --- Параметры (совпадают с DistrhoPluginInfo.h плагина) ---
enum Parameters {
    paramDry = 0,
    paramWet,
    paramAlgorithm,
    paramWidth,
    paramPredelay,
    paramDecay,
    paramLowCut,
    paramHighCut,
    paramDamp,
    paramCount
};

enum Algorithms { ALGORITHM_NREV = 0, ALGORITHM_NREV_B, ALGORITHM_STREV, ALGORITHM_COUNT };

// Пресет по умолчанию "Bright Plate" (DEFAULT_PRESET=1).
static const float DFPLATE_DEFAULTS[paramCount] = {
    80.0f, 20.0f, (float)ALGORITHM_NREV_B, 100.0f, 0.0f, 0.4f, 200.0f, 16000.0f, 13000.0f
};
