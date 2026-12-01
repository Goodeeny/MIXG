// MIX.G — фундаментальные типы сессии: параметр и слот.
#pragma once

#include "core/Types.h"

#include <atomic>
#include <cstdint>
#include <string>

namespace mixg {

// Параметр узла. Значение читает RT через fast-path; stamp двигается при
// изменении (для будущей ramp-очереди автоматизации).
struct Param {
    std::atomic<float>    value{0.0f};
    std::atomic<uint32_t> stamp{0};
};

// Уровень «посыл выключен» — ниже any слышимого порога в дБ.
constexpr float kSendOffDb = -200.0f;

// Слот вставки. Native-ядро задаётся type; pluginId — для CLAP/LV2/VST3.
// values — параметры ядра в порядке его KernelDesc::params (NaN = «по умолчанию»).
struct SlotModel {
    std::string          type;
    std::string          pluginId;
    std::atomic<uint8_t> bypass{0};
    std::atomic<uint8_t> valueCount{0};
    Param                values[kMaxKernelParams];
};

} // namespace mixg
