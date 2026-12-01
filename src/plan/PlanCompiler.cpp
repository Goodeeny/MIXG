#include "plan/PlanCompiler.h"

#include "core/Dsp.h"
#include "plan/KernelRegistry.h"

#include <algorithm>
#include <cstring>

namespace mixg {
namespace {

// --- выделение типовых буферов ---
float* allocFrames(int frames) {
    if (frames <= 0) return nullptr;
    return new float[static_cast<size_t>(frames)]();
}

DelayLine makeDelay(int size, int delaySamples = 0) {
    DelayLine d;
    const int sz = std::max(1, size);
    d.buf   = new float[static_cast<size_t>(sz)]();
    d.size  = sz;
    d.write = 0;
    d.delay = delaySamples;
    return d;
}

// --- параметры ---
inline float paramValue(const Param& p) noexcept { return p.value.load(std::memory_order_relaxed); }
inline bool  paramFlag(const std::atomic<uint8_t>& a) noexcept { return a.load(std::memory_order_relaxed) != 0; }
inline int   paramInt(const std::atomic<int>& a) noexcept { return a.load(std::memory_order_relaxed); }

// --- один слот модели → SlotSpec ---
void collectSlots(const ModelArray<SlotModel, kMaxSlots>& slots, uint8_t count,
                  SlotSpec* out, int& n) {
    n = 0;
    for (uint8_t i = 0; i < count && i < kMaxSlots; ++i) {
        out[n++] = SlotSpec{ slots[i].type.c_str(), paramFlag(slots[i].bypass) };
    }
}

// --- стрип ---
void buildStrip(const StripModel& src, StripNodeState& dst, int stripId,
                int sampleRate, int frames) {
    dst.stripId   = stripId;
    dst.physInput = paramInt(src.physInput);

    // Стартовые значения fast-path параметров.
    dst.faderDb.store(paramValue(src.faderDb), std::memory_order_relaxed);
    dst.trimDb.store(paramValue(src.trimDb),   std::memory_order_relaxed);
    dst.pan.store(paramValue(src.pan),         std::memory_order_relaxed);
    dst.mute.store(paramFlag(src.mute) ? 1 : 0, std::memory_order_relaxed);

    const int delaySize = std::max(1, delaySamplesFor(kMaxInputDelayMs, sampleRate));
    const int pdcSize   = std::max(1, delaySamplesFor(kMaxPdcMs, sampleRate));

    dst.inputDelay.L = makeDelay(delaySize);
    dst.inputDelay.R = makeDelay(delaySize);
    const int inputDelaySamples = std::max(0, delaySamplesFor(paramValue(src.inputDelayMs), sampleRate));
    dst.inputDelay.L.delay = inputDelaySamples;
    dst.inputDelay.R.delay = inputDelaySamples;

    dst.pdc.L = makeDelay(pdcSize);
    dst.pdc.R = makeDelay(pdcSize);
    dst.pdc.L.delay = 0;
    dst.pdc.R.delay = 0;

    dst.preL  = allocFrames(frames);
    dst.preR  = allocFrames(frames);
    dst.postL = allocFrames(frames);
    dst.postR = allocFrames(frames);

    SlotSpec specs[kMaxSlots];
    int count = 0;
    collectSlots(src.slots, src.slotCount.load(std::memory_order_relaxed), specs, count);
    dst.chainCount = fillChain(dst.chain, kMaxSlots, specs, count, sampleRate);
}

// --- шина ---
void buildBus(const BusModel& src, BusNodeState& dst, int busId, int sampleRate, int frames) {
    dst.busId = busId;
    dst.faderDb.store(paramValue(src.faderDb), std::memory_order_relaxed);
    dst.mute.store(paramFlag(src.mute) ? 1 : 0, std::memory_order_relaxed);
    dst.outTarget   = src.outTarget.load(std::memory_order_relaxed);
    dst.addToMaster = src.addToMaster.load(std::memory_order_relaxed);

    const int pdcSize = std::max(1, delaySamplesFor(kMaxPdcMs, sampleRate));
    dst.pdc.L = makeDelay(pdcSize);
    dst.pdc.R = makeDelay(pdcSize);
    dst.pdc.L.delay = 0;
    dst.pdc.R.delay = 0;

    dst.busL = allocFrames(frames);
    dst.busR = allocFrames(frames);

    SlotSpec specs[kMaxSlots];
    int count = 0;
    collectSlots(src.slots, src.slotCount.load(std::memory_order_relaxed), specs, count);
    dst.chainCount = fillChain(dst.chain, kMaxSlots, specs, count, sampleRate);
}

// --- выход ---
void buildOut(const OutputModel& src, OutputNodeState& dst, int sampleRate) {
    dst.physOut       = paramInt(src.physOutput);
    dst.enableMasterL = paramFlag(src.enabled[0]);
    dst.enableMasterR = paramFlag(src.enabled[1]);
    for (int b = 0; b < kMaxBuses; ++b) dst.enableBus[b] = paramFlag(src.enabled[2 + b]);
    dst.delaySamples  = std::max(0, delaySamplesFor(paramValue(src.delayMs), sampleRate));

    const int pdcSize = std::max(1, delaySamplesFor(kMaxPdcMs, sampleRate));
    dst.pdc = makeDelay(pdcSize);
}

} // namespace

std::unique_ptr<Plan> PlanCompiler::compile(const EngineModel& model,
                                            const Plan* prev,
                                            std::string* error) const {
    (void)prev;

    auto plan = std::make_unique<Plan>();
    plan->revision   = model.revision.load(std::memory_order_acquire);
    plan->sampleRate = model.sampleRate;
    plan->period     = model.period;
    plan->maxFrames  = model.period;

    const int sampleRate = model.sampleRate;
    const int frames     = model.period;
    const int nStrips    = model.stripCount.load(std::memory_order_relaxed);
    const int nBuses     = model.busCount.load(std::memory_order_relaxed);
    const int nOuts      = model.outCount.load(std::memory_order_relaxed);

    if (nStrips < 0 || nStrips > kMaxStrips ||
        nBuses  < 0 || nBuses  > kMaxBuses  ||
        nOuts   < 0 || nOuts   > kMaxOuts) {
        if (error) *error = "session size out of range";
        return nullptr;
    }

    // Узлы, содержащие атомики, не мувабельны: резервируем и строим на месте.
    plan->strips.reserve(nStrips);
    for (int i = 0; i < nStrips; ++i) {
        buildStrip(model.strips[static_cast<size_t>(i)],
                   plan->strips.emplace(), i, sampleRate, frames);
        if (paramFlag(model.strips[static_cast<size_t>(i)].active))
            plan->stripOrder.push_back(i);
    }

    plan->buses.reserve(nBuses);
    for (int b = 0; b < nBuses; ++b) {
        buildBus(model.buses[static_cast<size_t>(b)],
                 plan->buses.emplace(), b, sampleRate, frames);
        if (paramFlag(model.buses[static_cast<size_t>(b)].active))
            plan->busOrder.push_back(b);
    }

    plan->masterL = allocFrames(frames);
    plan->masterR = allocFrames(frames);
    plan->master.gainDb.store(paramValue(model.master.gainDb), std::memory_order_relaxed);
    plan->master.limiterThresh.store(paramValue(model.master.limiterThresh),
                                     std::memory_order_relaxed);
    plan->master.emergencyMute.store(paramFlag(model.master.emergencyMute) ? 1 : 0,
                                     std::memory_order_relaxed);

    plan->outs.reserve(nOuts);
    for (int o = 0; o < nOuts; ++o) {
        buildOut(model.outs[static_cast<size_t>(o)], plan->outs.emplace(), sampleRate);
    }

    return plan;
}

} // namespace mixg
