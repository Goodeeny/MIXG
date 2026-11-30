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
void collectSlots(const std::array<SlotModel, kMaxSlots>& slots, uint8_t count,
                  SlotSpec* out, int& n) {
    n = 0;
    for (uint8_t i = 0; i < count && i < kMaxSlots; ++i) {
        out[n++] = SlotSpec{ slots[i].type.c_str(), paramFlag(slots[i].bypass) };
    }
}

// --- стрип ---
void buildStrip(const StripModel& src, StripNodeState& dst, int sampleRate, int frames) {
    dst.stripId   = static_cast<int>(&dst - &dst);
    dst.physInput = paramInt(src.physInput);
    dst.faderDb   = paramValue(src.faderDb);
    dst.trimDb    = paramValue(src.trimDb);
    dst.pan       = paramValue(src.pan);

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
void buildBus(const BusModel& src, BusNodeState& dst, int sampleRate, int frames) {
    dst.faderDb     = paramValue(src.faderDb);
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

    plan->strips.resize(static_cast<size_t>(nStrips));
    for (int i = 0; i < nStrips; ++i) {
        buildStrip(model.strips[static_cast<size_t>(i)],
                   plan->strips[static_cast<size_t>(i)], sampleRate, frames);
        if (paramFlag(model.strips[static_cast<size_t>(i)].active))
            plan->stripOrder.push_back(i);
    }

    plan->buses.resize(static_cast<size_t>(nBuses));
    for (int b = 0; b < nBuses; ++b) {
        buildBus(model.buses[static_cast<size_t>(b)],
                 plan->buses[static_cast<size_t>(b)], sampleRate, frames);
        if (paramFlag(model.buses[static_cast<size_t>(b)].active))
            plan->busOrder.push_back(b);
    }

    plan->masterL = allocFrames(frames);
    plan->masterR = allocFrames(frames);
    plan->masterGainDb  = paramValue(model.master.gainDb);
    plan->limiterThresh = paramValue(model.master.limiterThresh);

    plan->outs.resize(static_cast<size_t>(nOuts));
    for (int o = 0; o < nOuts; ++o) {
        buildOut(model.outs[static_cast<size_t>(o)],
                 plan->outs[static_cast<size_t>(o)], sampleRate);
    }

    return plan;
}

} // namespace mixg
