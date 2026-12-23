#include "plan/PlanBuild.h"

#include "core/Dsp.h"
#include "plan/KernelRegistry.h"

#include <algorithm>

namespace mixg::detail {
namespace {

float* allocFrames(int frames) {
    if (frames <= 0) return nullptr;
    return new float[static_cast<size_t>(frames)]();
}

// Инициализация сглаживания узлов под текущие параметры модели.
// Без этого новый план стартует с дефолтных cur* (1.0 / 0.707 / 0) и на
// первом блоке плавно «догоняет» реальные фейдер/панораму/посылы — это
// слышимый скачок при пересборке плана (добавление канала/шины/FX и т.п.).
// Задавая cur* равными целям, первый блок начинается без рампы.
void initStripSmoothing(StripNodeState& s) {
    const float faderLin = dbToLin(s.faderDb.load(std::memory_order_relaxed));
    s.curGainL = faderLin;
    s.curGainR = faderLin;
    const bool muted = s.mute.load(std::memory_order_relaxed) != 0;
    s.curMute = muted ? 0.0f : 1.0f;
    const float pan = s.pan.load(std::memory_order_relaxed);
    const bool stereo = s.stereo.load(std::memory_order_relaxed) != 0;
    if (!stereo) {
        constexpr float kScale = -0.831783138f;
        const float panPos = (pan + 1.0f) * 0.5f;
        auto law = [](float x) { return x * (kScale * x + 1.0f - kScale); };
        s.curMainPanL = law(1.0f - panPos);
        s.curMainPanR = law(panPos);
    } else {
        s.curMainPanL = (pan > 0.0f) ? (1.0f - pan) : 1.0f;
        s.curMainPanR = (pan < 0.0f) ? (1.0f + pan) : 1.0f;
    }
    for (int k = 0; k < s.sendCount; ++k) {
        s.curSend[k] = dbToLin(s.sendDb[k].load(std::memory_order_relaxed));
    }
}

void initBusSmoothing(BusNodeState& b) {
    const float g = dbToLin(b.faderDb.load(std::memory_order_relaxed));
    b.curGain = g;
    b.curMute = b.mute.load(std::memory_order_relaxed) ? 0.0f : 1.0f;
    const float pan = b.pan.load(std::memory_order_relaxed);
    b.curPanL = (pan > 0.0f) ? (1.0f - pan) : 1.0f;
    b.curPanR = (pan < 0.0f) ? (1.0f + pan) : 1.0f;
    for (int k = 0; k < b.sendCount; ++k)
        b.curSend[k] = dbToLin(b.sendDb[k].load(std::memory_order_relaxed));
}

void initAuxSmoothing(AuxNodeState& a) {
    a.curGain = dbToLin(a.faderDb.load(std::memory_order_relaxed));
    a.curMute = a.mute.load(std::memory_order_relaxed) ? 0.0f : 1.0f;
    const float pan = a.pan.load(std::memory_order_relaxed);
    a.curPanL = (pan > 0.0f) ? (1.0f - pan) : 1.0f;
    a.curPanR = (pan < 0.0f) ? (1.0f + pan) : 1.0f;
}

void initFxSmoothing(FxNodeState& f) {
    f.curGain = dbToLin(f.faderDb.load(std::memory_order_relaxed));
    f.curMute = f.mute.load(std::memory_order_relaxed) ? 0.0f : 1.0f;
    const float pan = f.pan.load(std::memory_order_relaxed);
    f.curPanL = (pan > 0.0f) ? (1.0f - pan) : 1.0f;
    f.curPanR = (pan < 0.0f) ? (1.0f + pan) : 1.0f;
    const float dry = f.dryDb.load(std::memory_order_relaxed);
    f.curDry = (dry <= kSilenceDb) ? 0.0f : dbToLin(dry);
    for (int k = 0; k < f.sendCount; ++k)
        f.curSend[k] = dbToLin(f.sendDb[k].load(std::memory_order_relaxed));
}

DelayLine makeDelay(int size) {
    DelayLine d;
    const int sz = std::max(1, size);
    d.buf   = new float[static_cast<size_t>(sz)]();
    d.size  = sz;
    d.write = 0;
    d.delay = 0;
    return d;
}

// domain — домен приёмника (kScDomainStrip/kScDomainBus). Сайдчейн слота
// активен, только если он задан в ТОМ ЖЕ домене (кросс-доменные рёбра
// запрещены: они дали бы зависимость порядка между фазами рендера).
void collectSlots(const ModelArray<SlotModel, kMaxSlots>& slots, uint8_t count,
                  SlotSpec* out, float* valueStorage, int domain) {
    for (uint8_t i = 0; i < count && i < kMaxSlots; ++i) {
        const SlotModel& sm = slots[i];
        float* vals = valueStorage + static_cast<size_t>(i) * kMaxKernelParams;
        const int nv = std::min<int>(sm.valueCount.load(std::memory_order_relaxed),
                                    kMaxKernelParams);
        for (int k = 0; k < nv; ++k) vals[k] = paramValue(sm.values[k]);

        SlotSpec& spec = out[i];
        spec.type     = sm.type.c_str();
        spec.bypass   = paramFlag(sm.bypass);
        spec.values   = nv > 0 ? vals : nullptr;
        spec.n_values = nv;
        // Нативные ядра применяют параметры на RT-потоке по этим моделям.
        spec.liveParams = (nv > 0 && !isClapSlotType(sm.type.c_str()))
                            ? &sm.values[0] : nullptr;

        // Ключ слота: OFF — scEnabled=0; SELF — scEnabled=1, scSource<0
        // (свой сигнал); внешний — scEnabled=1, scSource >= 0 в домене приёмника.
        const int scDomain = sm.scDomain.load(std::memory_order_relaxed);
        const int scSrc    = sm.scSource.load(std::memory_order_relaxed);
        const bool scOn    = paramFlag(sm.scEnabled);
        const bool scExt   = scOn && scSrc >= 0 &&
                             domain != kScDomainNone && scDomain == domain;
        spec.scEnabled = scOn;
        spec.scSource  = scExt ? scSrc : -1;
        spec.scKeyMode = sm.scKeyMode.load(std::memory_order_relaxed);
        spec.scKeyFreq = paramValue(sm.scKeyFreq);
        spec.scKeyQ    = paramValue(sm.scKeyQ);
        spec.scGainDb  = paramValue(sm.scGainDb);
    }
}

} // namespace

// Собирает цепочку вставок из слотов модели (не в анонимном namespace —
// нужна снаружи, в PlanCompiler, для цепочки мастера).
void buildChain(ChainNode* nodes, int capacity,
                const ModelArray<SlotModel, kMaxSlots>& slots, uint8_t count,
                int sampleRate, int period, int* chainCount, int* latency,
                int domain, int8_t* slotToChain) {
    SlotSpec specs[kMaxSlots];
    float    values[static_cast<size_t>(kMaxSlots) * kMaxKernelParams]{};
    collectSlots(slots, count, specs, values, domain);
    *chainCount = fillChain(nodes, capacity, specs, count, sampleRate, period, slotToChain);
    *latency    = chainLatency(nodes, *chainCount);
}

int chainLatency(const ChainNode* chain, int count) noexcept {
    int sum = 0;
    for (int k = 0; k < count; ++k) {
        if (!chain[k].valid() || chain[k].bypass.load(std::memory_order_relaxed)) continue;
        sum += chain[k].latencySamples;
    }
    return sum;
}

void buildStrip(const StripModel& src, StripNodeState& dst, int stripId,
                int sampleRate, int frames) {
    dst.stripId    = stripId;
    dst.physInput  = paramInt(src.physInput);

    dst.faderDb.store(paramValue(src.faderDb), std::memory_order_relaxed);
    dst.trimDb.store(paramValue(src.trimDb),   std::memory_order_relaxed);
    dst.pan.store(paramValue(src.pan),         std::memory_order_relaxed);
    // inputDb — подтяжка сразу после АЦП, до trim и цепочки вставок.
    dst.inputDb.store(paramValue(src.inputDb), std::memory_order_relaxed);
    dst.mute.store(paramFlag(src.mute) ? 1 : 0, std::memory_order_relaxed);
    dst.muteGroup.store(src.muteGroup.load(std::memory_order_relaxed),
                        std::memory_order_relaxed);
    dst.solo.store(paramFlag(src.solo) ? 1 : 0, std::memory_order_relaxed);
    dst.phase.store(paramFlag(src.phase) ? 1 : 0, std::memory_order_relaxed);
    dst.mainOn.store(paramFlag(src.mainSend) ? 1 : 0, std::memory_order_relaxed);

    // Маршрутизация: группа как destination main + посылы (с пред/пост).
    dst.mainIn = paramInt(src.groupAssign);

    // Собираем только включённые посылы: пустые не тратят время в RT.
    // Индексы — единое пространство назначений (сабгруппы → AUX → FX).
    dst.sendCount = 0;
    for (int b = 0; b < kMaxDestBuses && dst.sendCount < kMaxSends; ++b) {
        const float level = paramValue(src.sends[b]);
        if (level <= kSilenceDb) continue;     // выключен (по умолчанию = -200 дБ)
        const bool pre = paramFlag(src.sendPre[b]);
        const int k = dst.sendCount++;
        dst.sendBus[k] = static_cast<uint8_t>(b);
        dst.sendPre[k] = pre ? 1 : 0;
        dst.sendDb[k].store(level, std::memory_order_relaxed);
        dst.sendPan[k].store(paramValue(src.sendPan[b]), std::memory_order_relaxed);
        dst.curSend[k] = 0.0f;   // без щелчка при старте
    }

    const int delaySize = std::max(1, delaySamplesFor(kMaxInputDelayMs, sampleRate));
    const int pdcSize   = std::max(1, delaySamplesFor(kMaxPdcMs, sampleRate));

    dst.inputDelay.L = makeDelay(delaySize);
    dst.inputDelay.R = makeDelay(delaySize);
    dst.inputDelaySamples = std::clamp(delaySamplesFor(paramValue(src.inputDelayMs), sampleRate),
                                       0, delaySize - 1);
    dst.inputDelay.L.delay = dst.inputDelaySamples;
    dst.inputDelay.R.delay = dst.inputDelaySamples;

    dst.pdc.L = makeDelay(pdcSize);
    dst.pdc.R = makeDelay(pdcSize);

    dst.preL  = allocFrames(frames);
    dst.preR  = allocFrames(frames);
    dst.postL = allocFrames(frames);
    dst.postR = allocFrames(frames);
    // Снимок PRE для рекордера (до фейдера): копия preL/preR или mono.
    dst.recPreL    = allocFrames(frames);
    dst.recPreR    = allocFrames(frames);
    dst.recPreMono = allocFrames(frames);
    // Моно-путь (default): рабочий буфер и источник отправок без панорамы.
    dst.mono     = allocFrames(frames);
    dst.postMono = allocFrames(frames);
    dst.stereo.store(src.stereo.load(std::memory_order_relaxed) ? 1 : 0,
                     std::memory_order_relaxed);
    // Второй физический вход стерео-пары: явный physInputR, иначе соседний.
    {
        const int inL = src.physInput.load(std::memory_order_relaxed);
        const int inR = src.physInputR.load(std::memory_order_relaxed);
        dst.physInputR = src.stereo.load(std::memory_order_relaxed)
                         ? (inR >= 0 ? inR : (inL >= 0 ? inL + 1 : -1)) : -1;
    }
    // Буфер ключа: каждый канал создаёт его всегда — на него могут ссылаться
    // чужие сайдчейны. Плата — 0.25 КБ на канал при блоке 64.
    dst.scKey = allocFrames(frames);
    // Тап спектра — всегда, но копирование идёт только при tapBuf ≠ nullptr.
    dst.tapBuf  = allocFrames(frames);
    dst.tapSlot = -1;

    buildChain(dst.chain, kMaxSlots, src.slots,
               src.slotCount.load(std::memory_order_relaxed), sampleRate, frames,
               &dst.chainCount, &dst.ownLatency, kScDomainStrip);
    // Сглаживание стартует с текущих параметров (без скачка на 1-м блоке).
    initStripSmoothing(dst);
}

void buildBus(const BusModel& src, BusNodeState& dst, int busId,
              int sampleRate, int frames) {
    dst.busId = busId;
    // Посылы сабгруппы: ТОЛЬКО в AUX (kAuxBase..kFxBase-1).
    dst.sendCount = 0;
    for (int b = kAuxBase; b < kFxBase && dst.sendCount < kMaxSends; ++b) {
        const float level = paramValue(src.sends[b]);
        if (level <= kSilenceDb) continue;
        const int k = dst.sendCount++;
        dst.sendBus[k] = static_cast<uint8_t>(b);
        dst.sendPre[k] = paramFlag(src.sendPre[b]) ? 1 : 0;
        dst.sendDb[k].store(level, std::memory_order_relaxed);
        dst.sendPan[k].store(paramValue(src.sendPan[b]), std::memory_order_relaxed);
        dst.curSend[k] = 0.0f;
    }
    dst.faderDb.store(paramValue(src.faderDb), std::memory_order_relaxed);
    dst.pan.store(paramValue(src.pan), std::memory_order_relaxed);
    dst.mute.store(paramFlag(src.mute) ? 1 : 0, std::memory_order_relaxed);
    dst.muteGroup.store(src.muteGroup.load(std::memory_order_relaxed),
                        std::memory_order_relaxed);
    dst.solo.store(paramFlag(src.solo) ? 1 : 0, std::memory_order_relaxed);
    dst.mainOn.store(paramFlag(src.addToMaster) ? 1 : 0, std::memory_order_relaxed);

    // outTarget в модели: 0 = мастер, b+1 = шина b. В плане: -1 = мастер.
    // Старое поле addToMaster сохранено для совместимости модели: если main
    // выключен — шина никуда не выводится (outTarget -2).
    const int target = src.outTarget.load(std::memory_order_relaxed);
    dst.outTarget = (target == 0) ? -1 : (target - 1);

    const int pdcSize = std::max(1, delaySamplesFor(kMaxPdcMs, sampleRate));
    dst.pdc.L = makeDelay(pdcSize);
    dst.pdc.R = makeDelay(pdcSize);

    dst.busL = allocFrames(frames);
    dst.busR = allocFrames(frames);
    dst.scKey = allocFrames(frames);
    dst.tapBuf  = allocFrames(frames);
    dst.tapSlot = -1;

    buildChain(dst.chain, kMaxSlots, src.slots,
               src.slotCount.load(std::memory_order_relaxed), sampleRate, frames,
               &dst.chainCount, &dst.ownLatency, kScDomainBus);
    initBusSmoothing(dst);
}

void buildOut(const OutputModel& src, OutputNodeState& dst, int sampleRate) {
    dst.physOut = paramInt(src.physOutput);
    for (int i = 0; i < kMaxOutSrc; ++i) dst.enable[i] = paramFlag(src.enabled[i]);
    dst.delaySamples  = std::max(0, delaySamplesFor(paramValue(src.delayMs), sampleRate));

    const int pdcSize = std::max(1, delaySamplesFor(kMaxOutputDelayMs, sampleRate));
    dst.pdc = makeDelay(pdcSize);
}

void buildAux(const AuxModel& src, AuxNodeState& dst, int auxId,
              int sampleRate, int frames) {
    dst.auxId = auxId;
    dst.faderDb.store(paramValue(src.faderDb), std::memory_order_relaxed);
    dst.pan.store(paramValue(src.pan), std::memory_order_relaxed);
    dst.mute.store(paramFlag(src.mute) ? 1 : 0, std::memory_order_relaxed);
    dst.muteGroup.store(src.muteGroup.load(std::memory_order_relaxed),
                        std::memory_order_relaxed);
    dst.postMaster.store(paramFlag(src.postMaster) ? 1 : 0, std::memory_order_relaxed);
    dst.matrixSrc.store(src.matrixSrc.load(std::memory_order_relaxed), std::memory_order_relaxed);
    const bool auxStereo = src.stereo.load(std::memory_order_relaxed) != 0;
    dst.stereo.store(auxStereo ? 1 : 0, std::memory_order_relaxed);

    const int pdcSize = std::max(1, delaySamplesFor(kMaxPdcMs, sampleRate));
    dst.pdc.L = makeDelay(pdcSize);
    dst.pdc.R = makeDelay(pdcSize);

    dst.auxL = allocFrames(frames);
    // Моно-AUX: правого буфера нет. Это сигнал для всей остальной системы:
    // если auxR == nullptr — это моно (Plan::run и отправки так и смотрят).
    dst.auxR = auxStereo ? allocFrames(frames) : nullptr;
    dst.tapBuf = allocFrames(frames);
    dst.tapSlot = -1;

    buildChain(dst.chain, kMaxSlots, src.slots,
               src.slotCount.load(std::memory_order_relaxed), sampleRate, frames,
               &dst.chainCount, &dst.ownLatency, kScDomainNone);
    initAuxSmoothing(dst);
}

void buildFx(const FxModel& src, FxNodeState& dst, int fxId,
             int sampleRate, int frames) {
    dst.fxId = fxId;
    // Посылы FX: ТОЛЬКО в AUX (kAuxBase..kFxBase-1).
    dst.sendCount = 0;
    for (int b = kAuxBase; b < kFxBase && dst.sendCount < kMaxSends; ++b) {
        const float level = paramValue(src.sends[b]);
        if (level <= kSilenceDb) continue;
        const int k = dst.sendCount++;
        dst.sendBus[k] = static_cast<uint8_t>(b);
        dst.sendPre[k] = paramFlag(src.sendPre[b]) ? 1 : 0;
        dst.sendDb[k].store(level, std::memory_order_relaxed);
        dst.sendPan[k].store(paramValue(src.sendPan[b]), std::memory_order_relaxed);
        dst.curSend[k] = 0.0f;
    }
    dst.faderDb.store(paramValue(src.faderDb), std::memory_order_relaxed);
    dst.pan.store(paramValue(src.pan), std::memory_order_relaxed);
    dst.dryDb.store(paramValue(src.dryDb), std::memory_order_relaxed);
    dst.mute.store(paramFlag(src.mute) ? 1 : 0, std::memory_order_relaxed);
    dst.muteGroup.store(src.muteGroup.load(std::memory_order_relaxed),
                        std::memory_order_relaxed);
    dst.toMaster.store(paramFlag(src.toMaster) ? 1 : 0, std::memory_order_relaxed);

    const int pdcSize = std::max(1, delaySamplesFor(kMaxPdcMs, sampleRate));
    dst.pdc.L = makeDelay(pdcSize);
    dst.pdc.R = makeDelay(pdcSize);

    dst.fxL = allocFrames(frames);
    dst.fxR = allocFrames(frames);
    dst.tapBuf = allocFrames(frames);
    dst.tapSlot = -1;

    buildChain(dst.chain, kMaxSlots, src.slots,
               src.slotCount.load(std::memory_order_relaxed), sampleRate, frames,
               &dst.chainCount, &dst.ownLatency, kScDomainNone);
    initFxSmoothing(dst);
}

} // namespace mixg::detail
