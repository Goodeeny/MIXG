#include "plan/KernelRegistry.h"

#include "dsp/Compressor.h"
#include "dsp/Delay.h"
#include "dsp/EQ8.h"
#include "dsp/Gate.h"

#include <algorithm>
#include <cstring>
#include <new>

namespace mixg {

namespace {

struct NativeEntry {
    const char* type;
    const KernelDesc& (*desc)();
};

const NativeEntry kNative[] = {
    { "gate",  &dsp::gateDesc  },
    { "eq8",   &dsp::eq8Desc   },
    { "comp",  &dsp::compDesc  },
    { "delay", &dsp::delayDesc },
};

// Выравнивание состояния под 16 байт — SSE-friendly.
constexpr size_t kStateAlign = 16;

} // namespace

const KernelDesc* findNativeKernel(const char* type) noexcept {
    if (!type || !type[0]) return nullptr;
    for (const auto& e : kNative) {
        if (std::strcmp(type, e.type) == 0) return &e.desc();
    }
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
    if (desc && desc->destroy) desc->destroy(state);
    ::operator delete(state, std::align_val_t(kStateAlign));
}

int fillChain(ChainNode* out, int maxNodes, const SlotSpec* slots, int slotCount,
              int sampleRate) {
    if (!out || maxNodes <= 0) return 0;
    int count = 0;
    const int lim = std::min({ slotCount, maxNodes, kMaxSlots });
    for (int i = 0; i < lim; ++i) {
        const KernelDesc* desc = findNativeKernel(slots[i].type);
        if (!desc) continue;
        void* st = makeKernelState(desc, sampleRate);
        if (!st) continue;

        ChainNode& node = out[count];
        node.desc   = desc;
        node.state  = st;
        node.bypass = slots[i].bypass;

        // Параметры слота из модели — до снятия latency.
        if (slots[i].values && slots[i].n_values > 0) {
            float values[kMaxKernelParams];
            const int np = std::min({ slots[i].n_values, static_cast<int>(desc->n_params),
                                     kMaxKernelParams });
            for (int p = 0; p < np; ++p) values[p] = slots[i].values[p];
            desc->set(st, values, slots[i].bypass);
        }

        node.latencySamples = desc->latency(st);
        ++count;
    }
    return count;
}

} // namespace mixg
