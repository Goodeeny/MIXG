// MIX.G — снимок SlotModel для перестановки/копирования слотов.
//
// SlotModel содержит std::atomic и не копируется. Для «move slot» нужен
// снимок: тип, id плагина, bypass, значения параметров. Вынесено из Api.cpp,
// чтобы держать роуты тоньше и переиспользовать в других местах control-слоя.
#pragma once

#include "plan/ModelParts.h"
#include "core/Types.h"

#include <cstring>
#include <string>

namespace mixg {

struct SlotSnapshot {
    std::string type;
    std::string pluginId;
    uint8_t     bypass = 0;
    uint8_t     valueCount = 0;
    float       values[kMaxKernelParams]{};
};

inline SlotSnapshot snapshotSlot(const SlotModel& src) {
    SlotSnapshot s;
    s.type = src.type;
    s.pluginId = src.pluginId;
    s.bypass = src.bypass.load(std::memory_order_relaxed);
    s.valueCount = src.valueCount.load(std::memory_order_relaxed);
    for (int i = 0; i < s.valueCount; ++i)
        s.values[i] = src.values[i].value.load(std::memory_order_relaxed);
    return s;
}

inline void restoreSlot(SlotModel& dst, const SlotSnapshot& s) {
    dst.type = s.type;
    dst.pluginId = s.pluginId;
    dst.bypass.store(s.bypass, std::memory_order_relaxed);
    for (int i = 0; i < s.valueCount; ++i)
        dst.values[i].value.store(s.values[i], std::memory_order_relaxed);
    dst.valueCount.store(s.valueCount, std::memory_order_relaxed);
}

inline void copySlot(SlotModel& dst, const SlotModel& src) {
    if (&dst == &src) return;
    restoreSlot(dst, snapshotSlot(src));
}

} // namespace mixg
