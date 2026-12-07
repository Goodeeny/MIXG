// MIX.G — экспорт Dragonfly-ядер как внешнего модуля (mixg-dragonfly.so).
// Нативные ядра на встроенных исходниках freeverb (Dragonfly Reverb, GPL-3).
#include "mixg_plugin.h"

#include "dsp/DragonflyHall.h"
#include "dsp/DragonflyRoom.h"
#include "dsp/DragonflyEarly.h"
#include "dsp/DragonflyPlate.h"

#include <vector>

namespace {

const std::vector<const mixg::KernelDesc*>& collect() {
    static const std::vector<const mixg::KernelDesc*> list = [] {
        std::vector<const mixg::KernelDesc*> v;
        if (auto* d = mixg::dsp::dfHallDesc())  v.push_back(d);
        if (auto* d = mixg::dsp::dfRoomDesc())  v.push_back(d);
        if (auto* d = mixg::dsp::dfEarlyDesc()) v.push_back(d);
        if (auto* d = mixg::dsp::dfPlateDesc()) v.push_back(d);
        return v;
    }();
    return list;
}

} // namespace

extern "C" {

uint32_t mixg_plugin_abi(void) { return MIXG_PLUGIN_ABI_VERSION; }

const mixg::KernelDesc* const* mixg_plugins(uint32_t* count) {
    const auto& v = collect();
    if (count) *count = static_cast<uint32_t>(v.size());
    return v.data();
}

} // extern "C"
