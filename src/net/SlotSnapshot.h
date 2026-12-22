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
    // Сайдчейн слота: без него перестановка слота сбрасывала ключ в OFF.
    uint8_t     scEnabled = 0;
    int         scSource = -1;
    uint8_t     scDomain = 0;
    uint8_t     scKeyMode = 0;
    float       scKeyFreq = 1000.0f;
    float       scKeyQ = 0.7f;
    float       scGainDb = 0.0f;
};

inline SlotSnapshot snapshotSlot(const SlotModel& src) {
    SlotSnapshot s;
    s.type = src.type;
    s.pluginId = src.pluginId;
    s.bypass = src.bypass.load(std::memory_order_relaxed);
    s.valueCount = src.valueCount.load(std::memory_order_relaxed);
    for (int i = 0; i < s.valueCount; ++i)
        s.values[i] = src.values[i].value.load(std::memory_order_relaxed);
    s.scEnabled = src.scEnabled.load(std::memory_order_relaxed);
    s.scSource = src.scSource.load(std::memory_order_relaxed);
    s.scDomain = src.scDomain.load(std::memory_order_relaxed);
    s.scKeyMode = src.scKeyMode.load(std::memory_order_relaxed);
    s.scKeyFreq = src.scKeyFreq.value.load(std::memory_order_relaxed);
    s.scKeyQ = src.scKeyQ.value.load(std::memory_order_relaxed);
    s.scGainDb = src.scGainDb.value.load(std::memory_order_relaxed);
    return s;
}

inline void restoreSlot(SlotModel& dst, const SlotSnapshot& s) {
    dst.type = s.type;
    dst.pluginId = s.pluginId;
    dst.bypass.store(s.bypass, std::memory_order_relaxed);
    for (int i = 0; i < s.valueCount; ++i)
        dst.values[i].value.store(s.values[i], std::memory_order_relaxed);
    dst.valueCount.store(s.valueCount, std::memory_order_relaxed);
    dst.scEnabled.store(s.scEnabled, std::memory_order_relaxed);
    dst.scSource.store(s.scSource, std::memory_order_relaxed);
    dst.scDomain.store(s.scDomain, std::memory_order_relaxed);
    dst.scKeyMode.store(s.scKeyMode, std::memory_order_relaxed);
    dst.scKeyFreq.value.store(s.scKeyFreq, std::memory_order_relaxed);
    dst.scKeyQ.value.store(s.scKeyQ, std::memory_order_relaxed);
    dst.scGainDb.value.store(s.scGainDb, std::memory_order_relaxed);
}

inline void copySlot(SlotModel& dst, const SlotModel& src) {
    if (&dst == &src) return;
    restoreSlot(dst, snapshotSlot(src));
}

} // namespace mixg
