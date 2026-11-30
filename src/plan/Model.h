// MIX.G — декларативная модель сессии (control-сторона).
// Только данные: компилятор плана читает модель и строит Plan.
// RT-поток эту модель НЕ видит — он видит только опубликованный Plan.
#pragma once

#include "core/Types.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <string>

namespace mixg {

// Параметр узла. Fast-path: atomic read на блок.
struct Param {
    std::atomic<float>   value{0.0f};
    std::atomic<uint32_t> stamp{0}; // инкремент при изменении — для ramp-очереди
};

struct SlotModel {
    std::atomic<uint8_t> bypass{0};
    std::string          type;       // native-ядро: "eq8"|"gate"|"comp"|"delay"|"limiter"|""
    std::string          pluginId;   // будущий CLAP/LV2/VST3
    // Для native-ядер: значения параметров читаются kernel-ом напрямую из Plan::state.
};

struct StripModel {
    std::string name;

    Param faderDb;       // -60..+10
    Param pan;           // -1..+1
    Param inputDb;       // подтяжка входа
    Param inputDelayMs;  // задержка выравнивания (физ.)
    Param trimDb;        // до chain

    std::atomic<uint8_t> mute{0};
    std::atomic<uint8_t> solo{0};
    std::atomic<uint8_t> phase{0};
    std::atomic<uint8_t> active{0};

    std::atomic<int>     physInput{-1};   // индекс в карте входов устройства
    std::atomic<int>     groupAssign{-1}; // шина как групповое назначение (-1 = прямой мастер)
    std::atomic<uint8_t> mainSend{1};

    Param sends[kMaxSends];            // уровень посыла в шину b
    std::atomic<uint8_t> sendPre[kMaxSends]{};

    std::array<SlotModel, kMaxSlots> slots;
    std::atomic<uint8_t> slotCount{0};
};

struct BusModel {
    std::string name;
    Param faderDb;
    std::atomic<uint8_t> mute{0};
    std::atomic<uint8_t> active{0};
    std::atomic<uint8_t> outTarget{0};   // 0 = мастер, b+1 = другая шина
    std::atomic<uint8_t> addToMaster{1};
    std::array<SlotModel, kMaxSlots> slots;
    std::atomic<uint8_t> slotCount{0};
    Param interSends[kMaxBuses];
};

struct OutputModel {
    // Кросс-точки: [0]=master L, [1]=master R, [2..2+kMaxBuses) = шины (моно-сумма).
    std::atomic<uint8_t> enabled[kMaxMatrixSrc];
    Param delayMs;                        // фиксированная задержка выхода
    std::atomic<int>     physOutput{-1};  // индекс физического выхода
    std::atomic<uint8_t> active{0};
};

struct MasterModel {
    Param gainDb;
    Param limiterThresh;   // dB, 0 = без лимитера
    std::atomic<uint8_t> emergencyMute{0};
    std::atomic<float>   soloAttnDb{-12.0f};
};

struct EngineModel {
    int sampleRate = 48000;
    int period     = 64;

    std::atomic<int> stripCount{0};
    std::atomic<int> busCount{0};
    std::atomic<int> outCount{0};

    std::array<StripModel,  kMaxStrips> strips;
    std::array<BusModel,    kMaxBuses>  buses;
    std::array<OutputModel, kMaxOuts>   outs;
    MasterModel master;

    // Версия модели: увеличивается любым структурным изменением (добавить/убрать/перепатчить).
    // Параметры версию не двигают.
    std::atomic<uint64_t> revision{0};

    void bumpRevision() noexcept { revision.fetch_add(1, std::memory_order_release); }
};

} // namespace mixg
