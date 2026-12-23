#include "plan/PlanCompiler.h"

#include "core/Dsp.h"
#include "plan/PlanBuild.h"
#include "plan/PlanPdc.h"
#include "plan/PlanRouting.h"

#include <algorithm>

namespace mixg {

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
    const int nAuxes     = model.auxCount.load(std::memory_order_relaxed);
    const int nFx        = model.fxCount.load(std::memory_order_relaxed);
    const int nOuts      = model.outCount.load(std::memory_order_relaxed);

    if (nStrips < 0 || nStrips > kMaxStrips ||
        nBuses  < 0 || nBuses  > kMaxBuses  ||
        nAuxes  < 0 || nAuxes  > kMaxAuxes  ||
        nFx     < 0 || nFx     > kMaxFx     ||
        nOuts   < 0 || nOuts   > kMaxOuts) {
        if (error) *error = "session size out of range";
        return nullptr;
    }

    // Узлы содержат атомики и не мувабельны: резервируем и строим на месте.
    plan->strips.reserve(nStrips);
    for (int i = 0; i < nStrips; ++i) {
        const StripModel& src = model.strips[static_cast<size_t>(i)];
        detail::buildStrip(src, plan->strips.emplace(), i, sampleRate, frames);
        if (detail::paramFlag(src.active)) plan->stripOrder.push_back(i);
    }

    plan->buses.reserve(nBuses);
    for (int b = 0; b < nBuses; ++b) {
        const BusModel& src = model.buses[static_cast<size_t>(b)];
        detail::buildBus(src, plan->buses.emplace(), b, sampleRate, frames);
        // Порядок исполнения шин определит layoutRouting (топология).
    }

    // AUX и FX — независимые узлы с собственной цепочкой эффектов.
    plan->auxes.reserve(nAuxes);
    for (int a = 0; a < nAuxes; ++a) {
        detail::buildAux(model.auxes[static_cast<size_t>(a)], plan->auxes.emplace(),
                         a, sampleRate, frames);
    }
    plan->fx.reserve(nFx);
    for (int f = 0; f < nFx; ++f) {
        detail::buildFx(model.fx[static_cast<size_t>(f)], plan->fx.emplace(),
                        f, sampleRate, frames);
    }

    plan->masterL = new float[static_cast<size_t>(std::max(1, frames))]();
    plan->masterR = new float[static_cast<size_t>(std::max(1, frames))]();
    for (int t = 1; t < Plan::kMaxMatrixTap; ++t) {
        plan->masterTapL[t] = new float[static_cast<size_t>(std::max(1, frames))]();
        plan->masterTapR[t] = new float[static_cast<size_t>(std::max(1, frames))]();
    }
    plan->master.gainDb.store(detail::paramValue(model.master.gainDb),
                              std::memory_order_relaxed);
    plan->master.pan.store(detail::paramValue(model.master.pan),
                           std::memory_order_relaxed);
    plan->master.limiterThresh.store(detail::paramValue(model.master.limiterThresh),
                                     std::memory_order_relaxed);
    plan->master.emergencyMute.store(detail::paramFlag(model.master.emergencyMute) ? 1 : 0,
                                     std::memory_order_relaxed);
    // Инициализация сглаживания мастера под текущие параметры (без скачка
    // на 1-м блоке после пересборки плана).
    {
        const float gdb = detail::paramValue(model.master.gainDb);
        const float panM = detail::paramValue(model.master.pan);
        const float thr  = detail::paramValue(model.master.limiterThresh);
        plan->master.curGain = dbToLin(gdb);
        plan->master.curPanL = panM > 0.0f ? 1.0f - panM : 1.0f;
        plan->master.curPanR = panM < 0.0f ? 1.0f + panM : 1.0f;
        plan->master.curLim  = (thr > 0.0f) ? std::min(1.0f, dbToLin(thr)) : 1.0f;
    }
    // Цепочка вставок мастера (как у канала).
    {
        int lat = 0;
        detail::buildChain(plan->master.chain, kMaxSlots, model.master.slots,
                           model.master.slotCount.load(std::memory_order_relaxed),
                           sampleRate, frames, &plan->master.chainCount, &lat,
                           kScDomainNone, &plan->master.slotToChain[0]);
    }

    // Моно-мастер (Main M/C): буфер + параметры + своя цепочка.
    {
        plan->monoMaster.mono = new float[static_cast<size_t>(std::max(1, frames))]();
        plan->monoMaster.mode.store(model.monoMaster.mode.load(std::memory_order_relaxed),
                                    std::memory_order_relaxed);
        plan->monoMaster.gainDb.store(detail::paramValue(model.monoMaster.gainDb),
                                      std::memory_order_relaxed);
        plan->monoMaster.mute.store(detail::paramFlag(model.monoMaster.mute) ? 1 : 0,
                                    std::memory_order_relaxed);
        plan->monoMaster.curGain = dbToLin(detail::paramValue(model.monoMaster.gainDb));
        plan->monoMaster.curMute = detail::paramFlag(model.monoMaster.mute) ? 0.0f : 1.0f;
        int lat = 0;
        detail::buildChain(plan->monoMaster.chain, kMaxSlots, model.monoMaster.slots,
                           model.monoMaster.slotCount.load(std::memory_order_relaxed),
                           sampleRate, frames, &plan->monoMaster.chainCount, &lat,
                           kScDomainNone);
    }

    // Соло-логика: считаем активные соло по стрипам и шинам.
    // Приглушение — параметр, его можно менять без пересборки плана.
    int soloCount = 0;
    for (int i = 0; i < nStrips; ++i) {
        soloCount += detail::paramFlag(model.strips[static_cast<size_t>(i)].solo) ? 1 : 0;
    }
    for (int b = 0; b < nBuses; ++b) {
        soloCount += detail::paramFlag(model.buses[static_cast<size_t>(b)].solo) ? 1 : 0;
    }
    for (int f = 0; f < static_cast<int>(model.fxCount.load(std::memory_order_relaxed)); ++f) {
        soloCount += detail::paramFlag(model.fx[static_cast<size_t>(f)].solo) ? 1 : 0;
    }
    plan->master.soloCount.store(soloCount, std::memory_order_relaxed);
    plan->master.muteGroupMask.store(
        model.muteGroupMask.load(std::memory_order_relaxed) |
        model.muteGroupToggle.load(std::memory_order_relaxed),
        std::memory_order_relaxed);
    plan->master.soloMuteDb.store(model.master.soloAttnDb.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);

    plan->outs.reserve(nOuts);
    for (int o = 0; o < nOuts; ++o) {
        detail::buildOut(model.outs[static_cast<size_t>(o)], plan->outs.emplace(), sampleRate);
    }

    // Сначала маршрутизация: даёт topo-порядок шин и ловит петли.
    if (!detail::layoutRouting(*plan)) {
        if (error) *error = "bus routing loop";
        return nullptr;
    }

    // PDC зависит от маршрутизации (глубина вложенности шин).
    detail::layoutPdc(*plan);
    return plan;
}

} // namespace mixg
