// MIX.G — построение узлов плана из модели (control-поток).
//
// Один проход: модель → узлы (буферы, кольца задержки, native-цепочки).
// PDC-раскладка выполняется отдельным шагом после построения всех узлов.
#pragma once

#include "plan/Model.h"
#include "plan/Plan.h"

namespace mixg::detail {

// Вспомогательные значения параметров модели.
inline float paramValue(const Param& p) noexcept {
    return p.value.load(std::memory_order_relaxed);
}
inline bool paramFlag(const std::atomic<uint8_t>& a) noexcept {
    return a.load(std::memory_order_relaxed) != 0;
}
inline int paramInt(const std::atomic<int>& a) noexcept {
    return a.load(std::memory_order_relaxed);
}

// Построить стрип. ownLatency = сумма задержек ядер цепочки.
void buildStrip(const StripModel& src, StripNodeState& dst, int stripId,
                int sampleRate, int frames);

// Построить шину.
void buildBus(const BusModel& src, BusNodeState& dst, int busId,
              int sampleRate, int frames);

// Построить выходную точку.
void buildOut(const OutputModel& src, OutputNodeState& dst, int sampleRate);

// Построить AUX-шину (монитор) и FX-канал.
void buildAux(const AuxModel& src, AuxNodeState& dst, int auxId,
              int sampleRate, int frames);
void buildFx(const FxModel& src, FxNodeState& dst, int fxId,
             int sampleRate, int frames);

// Построить цепочку вставок из слотов модели.
// domain — домен приёмника (kScDomainStrip для каналов, kScDomainBus для
// шин, kScDomainNone для AUX/FX/мастера — там сайдчейна нет).
void buildChain(ChainNode* nodes, int capacity,
                const ModelArray<SlotModel, kMaxSlots>& slots, uint8_t count,
                int sampleRate, int period, int* chainCount, int* latency,
                int domain, int8_t* slotToChain = nullptr);

// Задержка ядра с учётом bypass (байпас не тянет PDC).
int chainLatency(const ChainNode* chain, int count) noexcept;

} // namespace mixg::detail
