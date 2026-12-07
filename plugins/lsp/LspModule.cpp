// MIX.G — экспорт LSP-ядер как внешнего модуля (mixg-lsp.so).
//
// Модуль содержит нативные ядра на реальном lsp-dsp-units: Gate, Compressor,
// Limiter (и далее EQ/MB/De-esser). Движок загружает их через ABI
// (include/mixg_plugin.h) наравне со встроенными.
#include "mixg_plugin.h"

#include "dsp/LspGate.h"
#include "dsp/LspComp.h"
#include "dsp/LspLimiter.h"
#include "dsp/LspEq.h"
#include "dsp/LspGraphicEq.h"
#include "dsp/LspMbComp.h"
#include "dsp/LspDeEsser.h"

#include <vector>

namespace {

const std::vector<const mixg::KernelDesc*>& collect() {
    static const std::vector<const mixg::KernelDesc*> list = [] {
        std::vector<const mixg::KernelDesc*> v;
        if (auto* d = mixg::dsp::lspGateDesc())    v.push_back(d);
        if (auto* d = mixg::dsp::lspCompDesc())    v.push_back(d);
        if (auto* d = mixg::dsp::lspLimiterDesc()) v.push_back(d);
        if (auto* d = mixg::dsp::lspEqDesc())      v.push_back(d);
        if (auto* d = mixg::dsp::lspGraphicEqDesc()) v.push_back(d);
        if (auto* d = mixg::dsp::lspMbCompDesc())  v.push_back(d);
        if (auto* d = mixg::dsp::lspDeEsserDesc()) v.push_back(d);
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
