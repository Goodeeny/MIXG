// MIX.G — реестр native-ядер и создание их состояния (control-поток).
#pragma once

#include "core/Types.h"
#include "dsp/Kernel.h"
#include "plan/PlanNodes.h"

#include <vector>

namespace mixg {

// Найти дескриптор native-ядра по имени ("gate"/"eq8"/"comp"). nullptr — нет.
const KernelDesc* findNativeKernel(const char* type) noexcept;

// Справка о native-ядрах для UI (диалог выбора плагина).
struct NativeInfo {
    const char* type;
    const char* name;     // человеческое имя ("EQ 8", "Gate", ...)
    int         params;   // число параметров
};

// Таблица native-ядер в порядке для меню.
const std::vector<NativeInfo>& nativeKernelCatalog();

// Есть ли такое ядро (валидирует вход API до изменения модели).
inline bool hasKernel(const char* type) noexcept { return findNativeKernel(type) != nullptr; }

// Создать состояние ядра с дефолтными параметрами. nullptr — не удалось.
// Вызывать только из control-потока.
void* makeKernelState(const KernelDesc* desc, int sampleRate);

// Освободить состояние, созданное makeKernelState.
void freeKernelState(const KernelDesc* desc, void* state) noexcept;

// Описание одного слота для компиляции плана (без зависимостей от Model).
struct SlotSpec {
    const char* type;      // "" — пусто
    bool        bypass;
    const float* values;   // параметры ядра в порядке desc->params; nullptr — дефолты
    int          n_values;
    // Живые модели параметров слотов (для RT-set на блоке). nullptr — нет.
    const Param* liveParams = nullptr;

    // Сайдчейн слота (нормализованный домен приёмника).
    // scSource < 0 — ключ не используется.
    int          scSource   = -1;
    bool         scEnabled  = false;
    int          scKeyMode  = 0;
    float        scKeyFreq  = 1000.0f;
    float        scKeyQ     = 0.7f;
    float        scGainDb   = 0.0f;

    // Файловые ресурсы ядра (IR/NAM). nullptr/пусто — нет.
    const char*  irPath  = nullptr;
    const char*  namPath = nullptr;
};

// Заполнить цепочку узлов из описания слотов. Возвращает число созданных.
// latencySamples узла берётся после применения параметров слота.
// period — максимальный размер блока (нужен CLAP-плагину при activate).
int fillChain(ChainNode* out, int maxNodes, const SlotSpec* slots, int slotCount,
              int sampleRate, int period);

// Является ли тип слотом CLAP: "clap:<path>:<plugin-id>".
bool isClapSlotType(const char* type) noexcept;

} // namespace mixg
