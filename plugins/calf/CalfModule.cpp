// MIX.G — экспорт Calf-ядер (chorus/phaser) как внешнего модуля (mixg-calf.so).
//
// Ядра на реальном DSP Calf Studio Gear (LGPL-2.1+): header-only классы
// dsp::multichorus / dsp::simple_phaser. Движок загружает через ABI
// (include/mixg_plugin.h) наравне со встроенными.
#include "mixg_plugin.h"

#include "dsp/CalfChorus.h"
#include "dsp/CalfPhaser.h"

#include <vector>

namespace {

const std::vector<const mixg::KernelDesc*>& collect() {
    static const std::vector<const mixg::KernelDesc*> list = [] {
        std::vector<const mixg::KernelDesc*> v;
        if (auto* d = mixg::dsp::calfChorusDesc()) v.push_back(d);
        if (auto* d = mixg::dsp::calfPhaserDesc()) v.push_back(d);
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
