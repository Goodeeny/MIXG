// MIX.G — состояния узлов плана. Чистые данные; память выделяет Plan.
//
// Параметры, которые можно менять БЕЗ пересборки плана, хранятся здесь как
// std::atomic<float>: control-поток пишет, RT читает один раз на блок.
// Это fast-path для фейдеров, панорамы и кнопок.
#pragma once

#include "core/Dsp.h"
#include "core/Types.h"
#include "dsp/Kernel.h"

#include <atomic>

namespace mixg {

// Один узел цепочки вставок (native-ядро; позже — plugin-адаптер).
struct ChainNode {
    const KernelDesc* desc   = nullptr;
    void*             state  = nullptr;

    std::atomic<bool> bypass{false};
    std::atomic<uint8_t> pendingParamMask; // (зарезервировано под ramp-очередь)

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

// Стрип (входной канал). Изменяемые параметры — атомарные.
struct StripNodeState {
    int  stripId   = -1;
    int  physInput = -1;
    int  inputDelaySamples = 0;   // физическое выравнивание входа (на момент компиляции)
    int  ownLatency = 0;           // сумма latency ядер цепочки, сэмплы

    std::atomic<float>   faderDb{0.0f};
    std::atomic<float>   trimDb{0.0f};
    std::atomic<float>   pan{0.0f};
    std::atomic<uint8_t> mute{0};

    StereoDelay inputDelay;
    StereoDelay pdc;

    float* preL  = nullptr;
    float* preR  = nullptr;
    float* postL = nullptr;
    float* postR = nullptr;

    float curGainL = 1.0f;    // сглаживание фейдера между блоками
    float curGainR = 1.0f;
    float curMute  = 1.0f;

    int       chainCount = 0;
    ChainNode chain[kMaxSlots];
};

// Шина (группа).
struct BusNodeState {
    int busId = -1;

    std::atomic<float>   faderDb{0.0f};
    std::atomic<uint8_t> mute{0};

    uint8_t outTarget   = 0;
    uint8_t addToMaster = 1;
    int     ownLatency  = 0;      // сумма latency ядер цепочки шины

    StereoDelay pdc;

    float* busL = nullptr;
    float* busR = nullptr;

    float curGain = 1.0f;
    float curMute = 1.0f;

    int       chainCount = 0;
    ChainNode chain[kMaxSlots];
};

// Логический выход → физический канал.
struct OutputNodeState {
    int   physOut       = -1;

    std::atomic<uint8_t> enableMasterL{0};
    std::atomic<uint8_t> enableMasterR{0};
    std::atomic<uint8_t> enableBus[kMaxBuses];

    std::atomic<int> delaySamples{0};

    DelayLine pdc;
};

// Мастер-секция.
struct MasterNodeState {
    std::atomic<float>   gainDb{0.0f};
    std::atomic<float>   limiterThresh{0.0f};
    std::atomic<uint8_t> emergencyMute{0};

    float curGain = 1.0f;
    float curLim  = 1.0f;
};

} // namespace mixg
