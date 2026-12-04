// MIX.G — KernelDesc-адаптер для CLAP.
//
// Все CLAP-плагины используют ОДИН дескриптор. Он оборачивает clap::Instance:
//   state       = clap::Instance*  (или nullptr в оболочке, см. ниже)
//   values[]    = значения параметров в порядке Instance::params()
//   process     = Instance::process
//   latency     = Instance::latencySamples
//
// Жизненный цикл state здесь переопределён: init/destroy создают и удаляют
// сам Instance, поэтому fillChain не знает про плагины.
#include "clap/PluginBridge.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <vector>

namespace mixg::clap {
namespace {

// Значения параметров на экземпляр (control-поток) и их кэш для set().
struct State {
    // Магия: distinguishes CLAP-состояние от нативного (gate/eq8/comp/…).
    // без неё instanceOf() кастовал бы нативное состояние к State* и читал
    // мусор в inst → saveState() падал (SIGSEGV при /api/session/save).
    static constexpr uint32_t kMagic = 0x4D58474B; // 'MXGK'
    uint32_t   magic = kMagic;
    Instance*  inst  = nullptr;
    clap_id*   ids   = nullptr;   // id[] в порядке params()
    double*    cache = nullptr;   // последнее выставленное значение
    int        count = 0;
};

bool init(void* st, int sampleRate) {
    // Создание происходит вне ядра — см. makeClapKernel.
    auto* s = static_cast<State*>(st);
    (void)sampleRate;
    return s->inst != nullptr;
}

void reset(void*) {}

void destroy(void* st) {
    auto* s = static_cast<State*>(st);
    if (!s) return;
    delete s->inst;
    delete[] s->ids;
    delete[] s->cache;
    delete s;   // State выделяется обычным new в makeClapKernelState
}

void set(void* st, const float* values, bool bypass) {
    auto* s = static_cast<State*>(st);
    if (!s->inst) return;
    for (int i = 0; i < s->count; ++i) {
        const double v = static_cast<double>(values[i]);
        if (v == s->cache[i]) continue;
        s->cache[i] = v;
        s->inst->setParam(s->ids[i], v);
    }
    (void)bypass;   // hard-bypass реализуется на уровне ChainNode
}

void process(void* st, float* L, float* R, PFrames frames, const ScParams&) {
    auto* s = static_cast<State*>(st);
    if (s->inst) s->inst->process(L, R, static_cast<uint32_t>(frames));
}

int latency(const void* st) {
    const auto* s = static_cast<const State*>(st);
    return s->inst ? static_cast<int>(s->inst->latencySamples()) : 0;
}

// Моно: CLAP-плагин получает один вход. Пока передаём тот же буфер как L,R —
// плагин сам решит, что делать (у большинства mono-in/stereo-out это верно).
void processMono(void* st, float* buf, PFrames frames, const ScParams& sc) {
    process(st, buf, buf, frames, sc);
}

const KernelDesc kDesc = {
    "clap",
    0,           // параметров в дескрипторе нет: список приходит от плагина
    0,
    static_cast<uint32_t>(sizeof(State)),
    nullptr,
    nullptr,
    &init,
    &reset,
    &set,
    &process,
    &processMono,
    &latency,
    nullptr,
    &destroy,
};

} // namespace

const KernelDesc& clapKernelDesc() { return kDesc; }

Instance* instanceOf(void* state) noexcept {
    if (!state) return nullptr;
    // Нативные состояния (gate/eq8/comp/delay) — не State: нельзя читать
    // их как CLAP-состояние (иначе мусорный inst → crash).
    auto* s = static_cast<State*>(state);
    if (s->magic != State::kMagic) return nullptr;
    return s->inst;
}

void* makeClapKernelState(const std::string& path, const std::string& pluginId,
                         int sampleRate, int period, std::string* error) {
    auto inst = std::make_unique<Instance>();
    if (!inst->load(path, pluginId, error)) return nullptr;
    if (!inst->configure(sampleRate, period, error)) return nullptr;

    auto* s = new State();
    s->inst  = inst.release();
    s->count = static_cast<int>(s->inst->params().size());
    if (s->count > 0) {
        s->ids   = new clap_id[static_cast<size_t>(s->count)];
        s->cache = new double[static_cast<size_t>(s->count)]();
        for (int i = 0; i < s->count; ++i) {
            s->ids[i]   = s->inst->params()[static_cast<size_t>(i)].id;
            s->cache[i] = s->inst->params()[static_cast<size_t>(i)].def;
        }
    }
    return s;
}

} // namespace mixg::clap
