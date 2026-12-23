#include "plan/KernelRegistry.h"

#include "clap/PluginBridge.h"
#include "dsp/AmpSim.h"
#include "dsp/Compressor.h"
#include "dsp/Delay.h"
#include "dsp/DelayFx.h"
#include "dsp/EQ8.h"
#include "dsp/Gate.h"
#include "dsp/Generator.h"
#include "dsp/RComp.h"
#include "dsp/Reverb.h"
#include "dsp/SvtPreamp.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <new>
#include <string>
#include <vector>
#include <dlfcn.h>
#include <unistd.h>

#include "mixg_plugin.h"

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
    { "rcomp", &dsp::rcompDesc },
    { "delay",   &dsp::delayDesc },
    { "delayfx", &dsp::delayFxDesc },
    { "reverb",  &dsp::reverbDesc },
    { "ampsim",  &dsp::ampSimDesc },
    { "svtpreamp", &dsp::svtPreampDesc },
    { "gen",     &dsp::genDesc   },
};

// Выравнивание состояния под 16 байт — SSE-friendly.
constexpr size_t kStateAlign = 16;

// Человеческое имя ядра из модуля по его типу.
const char* humanNameFor(const char* type) {
    if (!type) return "Plugin";


    if (!std::strcmp(type, "lsplimiter")) return "LSP Limiter";
    if (!std::strcmp(type, "lspeq16"))    return "LSP Parametric EQ";
    if (!std::strcmp(type, "lspgeq32"))   return "LSP Graphic EQ";
    if (!std::strcmp(type, "lspmbcomp"))  return "LSP Multiband Comp";
    if (!std::strcmp(type, "lspdeesser")) return "LSP De-esser";
    if (!std::strcmp(type, "dfhall"))     return "Dragonfly Hall Reverb";
    if (!std::strcmp(type, "dfroom"))     return "Dragonfly Room Reverb";
    if (!std::strcmp(type, "dfearly"))    return "Dragonfly Early Reflections";
    if (!std::strcmp(type, "dfplate"))    return "Dragonfly Plate Reverb";
    if (!std::strcmp(type, "calfchorus")) return "Calf Chorus";
    if (!std::strcmp(type, "calfphaser")) return "Calf Phaser";
    if (!std::strcmp(type, "ircab")) return "Cabinet IR";
    if (!std::strcmp(type, "ampsim")) return "Amp Sim";
    if (!std::strcmp(type, "svtpreamp")) return "SVT Preamp";
    if (!std::strcmp(type, "rcomp"))   return "R_COMPRESSOR";
    return type;
}

// ---- Внешние модули плагинов (plugins/*.so через ABI) ----
struct ModuleEntry { void* handle; std::vector<const KernelDesc*> descs; };
std::vector<ModuleEntry>& modules() { static std::vector<ModuleEntry> m; return m; }
std::once_flag g_moduleOnce;

void loadModulesOnce() {
    namespace fs = std::filesystem;
    // Ищем каталог plugins/ рядом с бинарём и в текущей директории.
    std::vector<fs::path> dirs;
    std::error_code ec;
    char exe[4096];
    const ssize_t n = ::readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n > 0) {
        exe[n] = '\0';
        fs::path p(exe);
        dirs.push_back(p.parent_path() / "plugins");
        dirs.push_back(p.parent_path().parent_path() / "plugins");
    }
    dirs.push_back("plugins");

    for (const auto& dir : dirs) {
        if (!fs::is_directory(dir, ec)) continue;
        for (const auto& ent : fs::directory_iterator(dir, ec)) {
            if (ec) break;
            const auto& path = ent.path();
            if (path.extension() != ".so") continue;
            void* h = ::dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
            if (!h) continue;
            auto abiFn = reinterpret_cast<uint32_t (*)()>(
                ::dlsym(h, "mixg_plugin_abi"));
            auto listFn = reinterpret_cast<const KernelDesc* const* (*)(uint32_t*)>(
                ::dlsym(h, "mixg_plugins"));
            if (!abiFn || !listFn || abiFn() != MIXG_PLUGIN_ABI_VERSION) {
                ::dlclose(h); continue;
            }
            uint32_t cnt = 0;
            const KernelDesc* const* list = listFn(&cnt);
            ModuleEntry me; me.handle = h;
            for (uint32_t i = 0; i < cnt && list; ++i) if (list[i]) me.descs.push_back(list[i]);
            if (!me.descs.empty()) modules().push_back(std::move(me));
            else ::dlclose(h);
        }
    }
}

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
    // Внешние модули (plugins/*.so): Gate/Comp/Limiter/EQ/... из mixg-lsp.so.
    std::call_once(g_moduleOnce, &loadModulesOnce);
    for (const auto& mod : modules())
        for (const KernelDesc* d : mod.descs)
            if (d && d->type && std::strcmp(type, d->type) == 0) return d;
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
              int sampleRate, int period, int8_t* slotToChain) {
    if (!out || maxNodes <= 0) return 0;
    if (slotToChain) {
        for (int i = 0; i < kMaxSlots; ++i) slotToChain[i] = -1;
    }
    int count = 0;
    const int lim = std::min({ slotCount, maxNodes, kMaxSlots });
    for (int i = 0; i < lim; ++i) {
        ChainNode& node = out[count];

        // Пустой тип — слот пропускается (не создаёт узел). Плотный chain:
        // позиция узла не совпадает с индексом слота — API маппит через
        // chainIndexForSlot (число непустых слотов до него).
        if (!slots[i].type || !slots[i].type[0]) continue;

        // CLAP-плагин: "clap:<path>:<id>"
        if (isClapSlotType(slots[i].type)) {
            void* st = makeClapSlot(slots[i].type, sampleRate, period);
            if (!st) continue;          // не удалось — слот пропускается
            node.desc   = &clap::clapKernelDesc();
            node.state  = st;
            node.bypass = slots[i].bypass;
            applyClapParams(st, slots[i]);
            node.latencySamples = node.desc->latency(st);
            if (slotToChain) slotToChain[i] = static_cast<int8_t>(count);
            ++count;
            continue;
        }

        const KernelDesc* desc = findNativeKernel(slots[i].type);
        if (!desc) continue;
        void* st = makeKernelState(desc, sampleRate);
        if (!st) continue;

        if (slotToChain) slotToChain[i] = static_cast<int8_t>(count);
        node.desc   = desc;
        node.state  = st;
        node.bypass = slots[i].bypass;

        // Сайдчейн: домен уже нормализован компилятором плана.
        // scEnabled — ключ включён (SELF или внешний); OFF — 0.
        node.scSource = slots[i].scSource;
        node.scEnabled.store(slots[i].scEnabled ? 1 : 0,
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
            // Хвост — дефолты ядра (старая сессия могла сохранить меньше
            // параметров, чем теперь у ядра: comp 8→10, ampsim 8→10).
            for (int p = np; p < static_cast<int>(desc->n_params); ++p)
                values[p] = desc->params ? desc->params[p].def : 0.0f;
            desc->set(st, values, slots[i].bypass);
        }
        // Живые модели параметров — RT-set на каждом блоке (без гонки с control).
        node.liveParams = slots[i].liveParams;
        node.liveN    = slots[i].liveParams
                            ? std::min(slots[i].n_values, static_cast<int>(desc->n_params)) : 0;

        node.latencySamples = desc->latency(st);
        ++count;
    }
    // Пустые/невалидные слоты не имеют узла в chain. Для точек съёма
    // («pre slot N» у AUX-матрицы) мапим их на позицию, где слот стоял бы:
    // перед следующим узлом, либо после всей цепочки (== count).
    if (slotToChain) {
        int next = count;
        for (int i = lim - 1; i >= 0; --i) {
            if (slotToChain[i] < 0) slotToChain[i] = static_cast<int8_t>(next);
            else next = slotToChain[i];
        }
        for (int i = lim; i < kMaxSlots; ++i) slotToChain[i] = static_cast<int8_t>(count);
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
            { "rcomp", "R_COMPRESSOR", static_cast<int>(dsp::rcompDesc().n_params) },
            { "delay", "Delay",  static_cast<int>(dsp::delayDesc().n_params) },
            { "delayfx", "Delay FX", static_cast<int>(dsp::delayFxDesc().n_params) },
            { "reverb",  "Reverb",  static_cast<int>(dsp::reverbDesc().n_params) },
            { "ampsim",  "Amp Sim",  static_cast<int>(dsp::ampSimDesc().n_params) },
            { "svtpreamp", "SVT Preamp", static_cast<int>(dsp::svtPreampDesc().n_params) },
        };
        // Внешние модули (mixg-lsp.so и др.): ядра с человеческим именем по type.
        std::call_once(g_moduleOnce, &loadModulesOnce);
        for (const auto& mod : modules()) {
            for (const KernelDesc* d : mod.descs) {
                if (!d || !d->type) continue;
                c.push_back({ d->type, humanNameFor(d->type), static_cast<int>(d->n_params) });
            }
        }
        c.push_back({ "gen",   "Generator", static_cast<int>(dsp::genDesc().n_params) });
        return c;
    }();
    return catalog;
}

} // namespace mixg
