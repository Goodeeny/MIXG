// MIX.G — состояние узлов плана. Чистые данные, разделяемые strip/bus/output.
// Владение: память узлов выделяет и освобождает Plan; RT только читает/пишет.
#pragma once

#include "core/Dsp.h"
#include "core/Types.h"
#include "dsp/Kernel.h"

namespace mixg {

// Один узел цепочки вставок (native-ядро; позже — plugin-адаптер).
struct ChainNode {
    const KernelDesc* desc   = nullptr;
    void*             state  = nullptr;
    bool              bypass = false;

    // Латентность кэшируется на момент компиляции плана.
    int latencySamples = 0;

    bool valid() const noexcept { return desc && state; }
};

// --- Стерео-кольцо задержки (PDC и физ. задержки) ---
struct StereoDelay {
    DelayLine L;
    DelayLine R;

    void clear() noexcept { L.clear(); R.clear(); }

    void process(float* l, float* r, PFrames n) noexcept {
        L.process(l, l, n);
        R.process(r, r, n);
    }
};

// Стрип (входной канал).
struct StripNodeState {
    int  stripId   = -1;
    int  physInput = -1;

    float faderDb = 0.0f;
    float trimDb  = 0.0f;
    float pan     = 0.0f;

    StereoDelay inputDelay;   // физическая задержка входа
    StereoDelay pdc;          // выравнивание (PDC)

    float* preL  = nullptr;
    float* preR  = nullptr;
    float* postL = nullptr;
    float* postR = nullptr;

    float curGainL = 1.0f;    // сглаживание фейдера между блоками
    float curGainR = 1.0f;

    int       chainCount = 0;
    ChainNode chain[kMaxSlots];
};

// Шина (группа).
struct BusNodeState {
    int     busId       = -1;
    float   faderDb     = 0.0f;
    uint8_t outTarget   = 0;
    uint8_t addToMaster = 1;

    StereoDelay pdc;

    float* busL = nullptr;
    float* busR = nullptr;

    float curGain = 1.0f;

    int       chainCount = 0;
    ChainNode chain[kMaxSlots];
};

// Логический выход → физический канал.
struct OutputNodeState {
    int   physOut       = -1;
    bool  enableMasterL = false;
    bool  enableMasterR = false;
    bool  enableBus[kMaxBuses] = { false };

    int delaySamples = 0;

    DelayLine pdc;
};

} // namespace mixg
