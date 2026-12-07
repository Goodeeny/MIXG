#include "plan/KernelRegistry.h"

#include "clap/PluginBridge.h"
#include "dsp/Compressor.h"
#include "dsp/Delay.h"
#include "dsp/DelayFx.h"
#include "dsp/EQ8.h"
#include "dsp/Gate.h"
#include "dsp/Generator.h"
#include "dsp/Reverb.h"
#include "dsp/LspGate.h"
#include "dsp/LspComp.h"
#include "dsp/LspLimiter.h"

#include <algorithm>
#include <cstring>
#include <new>
#include <string>

namespace mixg {

namespace {

// "clap:<path>:<plugin-id>". Путь может содержать ':', поэтому разделитель —
// последний ':' перед ID (ID без ':').
constexpr const char* kClapPrefix = "clap:";

// Разобрать "clap:<path>:<id>" на части. false — формат неверный.
bool parseClapType(const char* type, std::string& path, std::string& id) {
    const std::string s(type);
    const size_t idSep = s.rfind(':');
    if (idSep == std::string::npos || idSep <= 5) return false;
    path = s.substr(5, idSep - 5);
    id   = s.substr(idSep + 1);
    return !path.empty() && !id.empty();
}

void* makeClapSlot(const char* type, int sampleRate, int period) {
    std::string path, id;
    if (!parseClapType(type, path, id)) return nullptr;
    return clap::makeClapKernelState(path, id, sampleRate, period, nullptr);
}

// Применить значения параметров CLAP-слота (в порядке params()).
void applyClapParams(void* state, const SlotSpec& spec) {
    if (!spec.values || spec.n_values <= 0) return;
    const KernelDesc& d = clap::clapKernelDesc();
    d.set(state, spec.values, spec.bypass);   // set не зависит от n_params
}

struct NativeEntry {
    const char* type;
    const KernelDesc& (*desc)();
};

const NativeEntry kNative[] = {
    { "gate",  &dsp::gateDesc  },
    { "eq8",   &dsp::eq8Desc   },
    { "comp",  &dsp::compDesc  },
    { "delay",   &dsp::delayDesc },
    { "delayfx", &dsp::delayFxDesc },
    { "reverb",  &dsp::reverbDesc },
    { "gen",     &dsp::genDesc   },
};

// Выравнивание состояния под 16 байт — SSE-friendly.
constexpr size_t kStateAlign = 16;

} // namespace

bool isClapSlotType(const char* type) noexcept {
    if (!type || std::strncmp(type, kClapPrefix, 5) != 0) return false;
    // Голый префикс "clap:" — не слот.
    return type[5] != '\0';
}

const KernelDesc* findNativeKernel(const char* type) noexcept {
    if (!type || !type[0]) return nullptr;
    for (const auto& e : kNative) {
        if (std::strcmp(type, e.type) == 0) return &e.desc();
    }
    // LSP-ядра: дескриптор может быть nullptr (сборка без LSP) — проверяем.
    if (std::strcmp(type, "lspgate") == 0) return dsp::lspGateDesc();
    if (std::strcmp(type, "lspcomp") == 0) return dsp::lspCompDesc();
    if (std::strcmp(type, "lsplimiter") == 0) return dsp::lspLimiterDesc();
    return nullptr;
}

void* makeKernelState(const KernelDesc* desc, int sampleRate) {
    if (!desc || desc->state_bytes == 0) return nullptr;

    void* st = ::operator new(desc->state_bytes, std::align_val_t(kStateAlign));
    std::memset(st, 0, desc->state_bytes);

    if (!desc->init(st, sampleRate)) {
        ::operator delete(st, std::align_val_t(kStateAlign));
        return nullptr;
    }

    // Дефолтные параметры.
    float values[kMaxKernelParams];
    const uint16_t np = std::min<uint16_t>(desc->n_params, kMaxKernelParams);
    for (uint16_t p = 0; p < np; ++p) values[p] = desc->params[p].def;
    desc->set(st, values, false);

    return st;
}

void freeKernelState(const KernelDesc* desc, void* state) noexcept {
    if (!state) return;

    // CLAP-ядро создаёт состояние обычным new и само удаляет его в destroy().
    // Остальные ядра — сырые буферы с выравниванием 16.
    if (desc == &clap::clapKernelDesc()) {
        desc->destroy(state);
        return;
    }

    if (desc && desc->destroy) desc->destroy(state);
    ::operator delete(state, std::align_val_t(kStateAlign));
}

int fillChain(ChainNode* out, int maxNodes, const SlotSpec* slots, int slotCount,
              int sampleRate, int period) {
    if (!out || maxNodes <= 0) return 0;
    int count = 0;
    const int lim = std::min({ slotCount, maxNodes, kMaxSlots });
    for (int i = 0; i < lim; ++i) {
        ChainNode& node = out[count];

        // CLAP-плагин: "clap:<path>:<id>"
        if (isClapSlotType(slots[i].type)) {
            void* st = makeClapSlot(slots[i].type, sampleRate, period);
            if (!st) continue;          // не удалось — слот пропускается
            node.desc   = &clap::clapKernelDesc();
            node.state  = st;
            node.bypass = slots[i].bypass;
            applyClapParams(st, slots[i]);
            node.latencySamples = node.desc->latency(st);
            ++count;
            continue;
        }

        const KernelDesc* desc = findNativeKernel(slots[i].type);
        if (!desc) continue;
        void* st = makeKernelState(desc, sampleRate);
        if (!st) continue;

        node.desc   = desc;
        node.state  = st;
        node.bypass = slots[i].bypass;

        // Сайдчейн: домен уже нормализован компилятором плана.
        node.scSource = slots[i].scSource;
        node.scEnabled.store(slots[i].scEnabled && slots[i].scSource >= 0 ? 1 : 0,
                             std::memory_order_relaxed);
        node.scKeyMode.store(static_cast<uint8_t>(slots[i].scKeyMode),
                             std::memory_order_relaxed);
        node.scKeyFreq.store(slots[i].scKeyFreq, std::memory_order_relaxed);
        node.scKeyQ.store(slots[i].scKeyQ, std::memory_order_relaxed);
        node.scGain.store(slots[i].scGainDb, std::memory_order_relaxed);

        // Параметры слота из модели — до снятия latency.
        if (slots[i].values && slots[i].n_values > 0) {
            float values[kMaxKernelParams];
            const int np = std::min({ slots[i].n_values, static_cast<int>(desc->n_params),
                                     kMaxKernelParams });
            for (int p = 0; p < np; ++p) values[p] = slots[i].values[p];
            desc->set(st, values, slots[i].bypass);
        }
        // Живые модели параметров — RT-set на каждом блоке (без гонки с control).
        node.liveParams = slots[i].liveParams;
        node.liveN    = slots[i].liveParams
                            ? std::min(slots[i].n_values, static_cast<int>(desc->n_params)) : 0;

        node.latencySamples = desc->latency(st);
        ++count;
    }
    return count;
}

const std::vector<NativeInfo>& nativeKernelCatalog() {
    // Порядок — как в меню выбора плагина: сначала часто используемые обработки.
    static const std::vector<NativeInfo> catalog = [] {
        std::vector<NativeInfo> c = {
            { "eq8",   "EQ 8",   static_cast<int>(dsp::eq8Desc().n_params) },
            { "gate",  "Gate",   static_cast<int>(dsp::gateDesc().n_params) },
            { "comp",  "Comp",   static_cast<int>(dsp::compDesc().n_params) },
            { "delay", "Delay",  static_cast<int>(dsp::delayDesc().n_params) },
            { "delayfx", "Delay FX", static_cast<int>(dsp::delayFxDesc().n_params) },
            { "reverb",  "Reverb",  static_cast<int>(dsp::reverbDesc().n_params) },
        };
        // LSP-ядра — только если LSP доступен в сборке.
        if (const KernelDesc* g = dsp::lspGateDesc())
            c.push_back({ "lspgate", "LSP Gate", static_cast<int>(g->n_params) });
        if (const KernelDesc* c2 = dsp::lspCompDesc())
            c.push_back({ "lspcomp", "LSP Compressor", static_cast<int>(c2->n_params) });
        if (const KernelDesc* c3 = dsp::lspLimiterDesc())
            c.push_back({ "lsplimiter", "LSP Limiter", static_cast<int>(c3->n_params) });
        c.push_back({ "gen",   "Generator", static_cast<int>(dsp::genDesc().n_params) });
        return c;
    }();
    return catalog;
}

} // namespace mixg
