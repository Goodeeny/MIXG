// MIX.G — экспорт нативного AmpForge Chain как внешнего модуля (mixg-ampforge.so).
//
// Порт DSP из AmpForge (github.com/Loursy/ampforge, GPL-3.0+) + NAM
// (NeuralAmpModelerCore, MIT). Движок грузит через ABI (include/mixg_plugin.h).
#include "mixg_plugin.h"

#include "dsp/AmpForgeChain.h"

#include <vector>

namespace {

const std::vector<const mixg::KernelDesc*>& collect() {
    static const std::vector<const mixg::KernelDesc*> list = [] {
        std::vector<const mixg::KernelDesc*> v;
        if (auto* d = mixg::dsp::ampForgeChainDesc()) v.push_back(d);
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
