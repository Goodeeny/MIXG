// MIX.G — общие типы, константы и пределы движка.
// Единственный источник истины: размеры массивов и временные рамки.
// Без зависимостей — включают и RT-, и control-код.
#pragma once

#include <cstddef>
#include <cstdint>

namespace mixg {

// --- Базовые типы аудио ---
using Sample    = float;
using PFrames   = uint32_t;   // кадров в блоке
using SamplePos = int64_t;    // номер сэмпла
using SampleCnt = int64_t;
using Gain      = float;

// --- Размеры fixed-matrix (всё выделяется под максимум заранее) ---
constexpr int kMaxStrips     = 64;
constexpr int kMaxBuses      = 16;   // сабгруппы (subgroup) — они же входят в master
constexpr int kMaxAuxes      = 16;   // AUX-шины: сущности DSP, отдельные от сабгрупп
constexpr int kMaxFx         = 16;   // FX-каналы (сейчас: отдельный тип шины)
constexpr int kMaxOuts       = 64;
constexpr int kMaxSlots      = 8;
constexpr int kMaxSends      = kMaxBuses + kMaxAuxes + kMaxFx;   // один список шин назначения
constexpr int kMaxMatrixSrc  = 2 + kMaxBuses;   // master L/R + сабгруппы
constexpr int kMaxDevIn      = 128;
constexpr int kMaxDevOut     = 128;
constexpr int kMaxKernelParams = 160;           // верхний предел параметров ядра (AmpForge = 129)
constexpr int kMaxScSources   = 1;              // сайдчейн на слот: один источник

// Домены сайдчейна: ключ и приёмник обязаны быть в одном домене.
//   strip — каналы между собой, bus — сабгруппы между собой.
// Кросс-доменные рёбра запрещены (см. docs/sidechain.md).
constexpr int kScDomainNone  = 0;
constexpr int kScDomainStrip = 1;
constexpr int kScDomainBus   = 2;

// Режимы детектора ключа (совпадают с ScParams::keyMode).
constexpr int kKeyFilterOff = 0;
constexpr int kKeyFilterBp  = 1;
constexpr int kKeyFilterLp  = 2;
constexpr int kKeyFilterHp  = 3;

// --- Блок ---
constexpr int kMaxBlock   = 4096;
constexpr int kMinPeriod  = 16;
constexpr int kMaxPeriod  = kMaxBlock;

// --- Временные рамки задержек ---
constexpr float kMaxPdcMs         = 250.0f;
constexpr float kMaxInputDelayMs  = 500.0f;
constexpr float kMaxOutputDelayMs = 1000.0f;

// --- Шины назначения (сабгруппы, AUX, FX) в едином индексе ---
constexpr int kAuxBase     = kMaxBuses;
constexpr int kAuxLimit    = kMaxBuses + kMaxAuxes;
constexpr int kFxBase      = kAuxLimit;
constexpr int kFxLimit     = kFxBase + kMaxFx;
constexpr int kMaxDestBuses = kFxLimit;    // единое индексное пространство назначений

// Индексы шин назначения и списки посылов хранятся в uint8_t (плотные hot-структуры).
static_assert(kMaxDestBuses <= 255, "индекс назначения не помещается в uint8_t");
static_assert(kMaxSends <= 255,     "индекс посыла не помещается в uint8_t");

// --- Уровни ---
constexpr float kSilenceDb   = -100.0f;   // ниже — считаем тишиной
constexpr float kSilenceLin  = 1.0e-5f;   // амплитуда ниже — тишина
constexpr float kLogFloorLin = 1.0e-9f;   // предел для log() → -180 дБ
constexpr float kLogFloorDb  = -180.0f;

// --- Защита ---
constexpr float kMaxGainReductionDb = 60.0f;   // потолок GR компрессора
constexpr float kDenormalFloor      = 1.0e-27f;

// --- Утилита: ёмкость кольца для задержки в мс ---
constexpr int delaySamplesFor(float ms, int sampleRate) noexcept {
    return static_cast<int>(ms * static_cast<float>(sampleRate) / 1000.0f);
}

// --- Сайдчейн: описание источника ключа ---
// Значения хранятся в модели (control-сторона) и компилируются в Plan.
// Индекс источника — в домене приёмника (канал или сабгруппа), поэтому
// кросс-доменных путей по построению не возникает.
struct SidechainDef {
    int  enabled  = 0;              // 0 = ключ по собственному сигналу
    int  source   = -1;             // индекс канала/шины-источника (−1 = нет)
    int  domain   = kScDomainNone;  // kScDomainStrip | kScDomainBus
    int  keyMode  = kKeyFilterOff;  // фильтр ключа
    float keyFreq = 1000.0f;        // Гц
    float keyQ    = 0.7f;
    float gainDb  = 0.0f;           // подтяжка ключа
};

} // namespace mixg
