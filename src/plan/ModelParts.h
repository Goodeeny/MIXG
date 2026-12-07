// MIX.G — фундаментальные типы сессии: параметр и слот.
#pragma once

#include "core/Types.h"

#include <atomic>
#include <cstdint>
#include <string>

namespace mixg {

// Параметр узла. Значение читает RT через fast-path; stamp двигается при
// изменении (для будущей ramp-очереди автоматизации).
struct Param {
    std::atomic<float>    value{0.0f};
    std::atomic<uint32_t> stamp{0};
};

// Уровень «посыл выключен» — ниже any слышимого порога в дБ.
constexpr float kSendOffDb = -200.0f;

// Слот вставки. Native-ядро задаётся type; pluginId — для CLAP/LV2/VST3.
// values — параметры ядра в порядке его KernelDesc::params (NaN = «по умолчанию»).
//
// Сайдчейн — свойство СЛОТА, а не ядра: его читает любой detector-ядро
// (gate/comp/динамическая полоса EQ8) через ScParams. Поля атомарные —
// источники можно менять без пересборки плана (меняется только домен —
// это структурное изменение и требует пересборки).
struct SlotModel {
    std::string          type;
    std::string          pluginId;
    std::atomic<uint8_t> bypass{0};
    std::atomic<uint8_t> valueCount{0};
    Param                values[kMaxKernelParams];

    // --- Файловые ресурсы ядра (IR/NAM и т.п.) ---
    // Хранятся в модели, чтобы переживать пересборку плана и сохраняться
    // в сессию. PlanBuild перезагружает их в свежее состояние ядра через
    // desc->loadFile после init.
    std::string          irPath;   // kind=0 (импульс/IR)
    std::string          namPath;  // kind=1 (NAM-модель)

    // --- Сайдчейн слота ---
    std::atomic<uint8_t> scEnabled{0};
    std::atomic<int>     scSource{-1};        // индекс внутри ДОМЕНА приёмника
    std::atomic<uint8_t> scDomain{kScDomainNone};
    std::atomic<uint8_t> scKeyMode{kKeyFilterOff};
    Param                scKeyFreq;
    Param                scKeyQ;
    Param                scGainDb;

    void resetSidechain() noexcept {
        scEnabled.store(0, std::memory_order_relaxed);
        scSource.store(-1, std::memory_order_relaxed);
        scDomain.store(kScDomainNone, std::memory_order_relaxed);
        scKeyMode.store(kKeyFilterOff, std::memory_order_relaxed);
        scKeyFreq.value.store(1000.0f, std::memory_order_relaxed);
        scKeyQ.value.store(0.7f, std::memory_order_relaxed);
        scGainDb.value.store(0.0f, std::memory_order_relaxed);
    }
};

} // namespace mixg
