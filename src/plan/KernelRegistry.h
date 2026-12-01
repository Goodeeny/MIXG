// MIX.G — реестр native-ядер и создание их состояния (control-поток).
#pragma once

#include "core/Types.h"
#include "dsp/Kernel.h"
#include "plan/PlanNodes.h"

namespace mixg {

// Найти дескриптор native-ядра по имени ("gate"/"eq8"/"comp"). nullptr — нет.
const KernelDesc* findNativeKernel(const char* type) noexcept;

// Есть ли такое ядро (валидирует вход API до изменения модели).
inline bool hasKernel(const char* type) noexcept { return findNativeKernel(type) != nullptr; }

// Создать состояние ядра с дефолтными параметрами. nullptr — не удалось.
// Вызывать только из control-потока.
void* makeKernelState(const KernelDesc* desc, int sampleRate);

// Освободить состояние, созданное makeKernelState.
void freeKernelState(void* state) noexcept;

// Описание одного слота для компиляции плана (без зависимостей от Model).
struct SlotSpec {
    const char* type;    // "" — пусто
    bool        bypass;
};

// Заполнить цепочку узлов из описания слотов. Возвращает число созданных.
int fillChain(ChainNode* out, int maxNodes, const SlotSpec* slots, int slotCount,
              int sampleRate);

} // namespace mixg
