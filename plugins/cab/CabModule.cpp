// MIX.G — экспорт IR-конвольвера кабинетов как внешнего модуля (mixg-cab.so).
#include "mixg_plugin.h"

#include "dsp/CabIr.h"

#include <vector>

namespace {

const std::vector<const mixg::KernelDesc*>& collect() {
    static const std::vector<const mixg::KernelDesc*> list = [] {
        std::vector<const mixg::KernelDesc*> v;
        if (auto* d = mixg::dsp::cabIrDesc()) v.push_back(d);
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
