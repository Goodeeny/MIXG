// MIX.G — декларативная модель сессии (control-сторона).
// Только данные: компилятор плана читает модель и строит Plan.
// RT-поток эту модель НЕ видит — он видит только опубликованный Plan.
//
// Все массивы моделей — ModelArray: он гарантированно конструирует элементы.
// std::array здесь неприменим: у агрегатов с std::atomic нет неявного
// конструктора по умолчанию, и std::array их не инициализирует.
#pragma once

#include "core/Types.h"
#include "plan/ModelArray.h"
#include "plan/ModelParts.h"

#include <atomic>
#include <cstdint>
#include <string>

namespace mixg {

struct StripModel {
    StripModel() {
        // Посыл по умолчанию выключен, иначе strip отправляет во все шины.
        for (int b = 0; b < kMaxSends; ++b) sends[b].value.store(kSendOffDb);
    }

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

    ModelArray<Param, kMaxSends>    sends;      // уровень посыла в шину b
    std::atomic<uint8_t> sendPre[kMaxSends]{};

    ModelArray<SlotModel, kMaxSlots> slots;
    std::atomic<uint8_t> slotCount{0};
};

struct BusModel {
    std::string name;
    Param faderDb;
    std::atomic<uint8_t> mute{0};
    std::atomic<uint8_t> solo{0};
    std::atomic<uint8_t> active{0};
    std::atomic<uint8_t> outTarget{0};   // 0 = мастер, b+1 = другая шина
    std::atomic<uint8_t> addToMaster{1};
    ModelArray<SlotModel, kMaxSlots> slots;
    std::atomic<uint8_t> slotCount{0};
    ModelArray<Param, kMaxBuses>     interSends;
};

struct OutputModel {
    // Кросс-точки: [0]=master L, [1]=master R, [2..2+kMaxBuses) = шины (моно-сумма).
    std::atomic<uint8_t> enabled[kMaxMatrixSrc]{};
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

    ModelArray<StripModel,  kMaxStrips> strips;
    ModelArray<BusModel,    kMaxBuses>  buses;
    ModelArray<OutputModel, kMaxOuts>   outs;
    MasterModel master;

    // Версия модели: увеличивается любым структурным изменением (добавить/убрать/перепатчить).
    // Параметры версию не двигают.
    std::atomic<uint64_t> revision{0};

    void bumpRevision() noexcept { revision.fetch_add(1, std::memory_order_release); }
};

} // namespace mixg
