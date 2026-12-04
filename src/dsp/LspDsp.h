// MIX.G — мост к lsp-dsp-units.
//
// Единственное место, где движок знает про LSP. Если библиотека не собрана,
// MIXG_HAVE_LSP_DSP не определён, и движок собирается без неё (EQ8 тогда
// использует свои биквады — см. EQ8.cpp).
//
// Здесь же инкапсулированы неочевидные правила LSP:
//   * set_*() не применяются без update_settings();
//   * Equalizer::init(n, firRank, nullptr) — firRank обязателен даже для IIR;
//   * линковать статически: в .so таблица указателей dsp-lib локальна.
#pragma once

#include <cstddef>
#include <cstdint>

namespace mixg::dsp::lsp {

// Доступно ли ускорение LSP в этой сборке.
bool available();

// 8-полосный IIR-эквалайзер (dspu::Equalizer в режиме EQM_IIR).
class Peq8 {
public:
    Peq8() = default;
    ~Peq8();
    Peq8(const Peq8&) = delete;
    Peq8& operator=(const Peq8&) = delete;

    // Инициализация (control-поток). false — LSP недоступен или ошибка.
    bool init(int sampleRate);

    // Обновить одну полосу. Тип — в терминах LSP (см. mapBandType).
    // Вызывается из control/set, не из RT-цикла.
    void setBand(int index, int lspType, float freq, float gainDb, float q);

    // Применить накопленные изменения каскадов СРАЗУ, в вызывающем потоке.
    //
    // Нужно потому, что Equalizer::process() первым делом зовёт
    // reconfigure() — перестройку банка каскадов. Если не «прогреть» её
    // здесь (control-поток), перестройка случится внутри RT-блока и даст
    // разрыв сигнала — на слух щелчок/скрип при движении GAIN.
    // Сэмплов не обрабатывает: process(out, in, 0) только перестраивает.
    void applyPending();

    // Обработка стерео блока in-place. Только RT-поток.
    void process(float* L, float* R, int frames);
    // Моно: один канал, один экземпляр Equalizer (вдвое дешевле стерео).
    void processMono(float* buf, int frames);

    // Сброс состояния фильтров (без реинициализации).
    void reset();

    // Включена ли кроссфейд-передача от старого фильтра к новому.
    bool fading() const;

    void destroy();

private:
    void* impl_ = nullptr;   // lsp::dspu::Equalizer*, скрыт от заголовка
    bool  ready_ = false;
};

// Сколько полос у Peq8 (фиксировано: 8 статических).
constexpr int kPeq8Bands = 8;

// Тип полосы → FLT_BT_* LSP. Принимает kDBell…kDNotch (см. EQ8.h).
// Вне диапазона — FLT_BT_RLC_BELL.
int dynLspType(int dynType);

// Динамическая полоса: детектор (Sidechain) + кривая сжатия (Compressor) +
// вариативный фильтр (DynamicFilters). Собирается из трёх частей LSP —
// готового «dynamic filter with sidechain» в dspu нет.
//
// RT-контракт: process() не выделяет память и не блокирует. Буферы
// (ключ, gain, env) выделяются в init() под maximum frames.
class DynBand {
public:
    DynBand() = default;
    ~DynBand();
    DynBand(const DynBand&) = delete;
    DynBand& operator=(const DynBand&) = delete;

    // lspType — FLT_BT_* из filters/common.h. maxFrames — верхняя граница блока.
    bool init(int sampleRate, int maxFrames, uint32_t lspType);

    // Сменить тип фильтра полосы (control-поток; пересборка каскадов).
    void setType(uint32_t lspType);

    // Параметры полосы и динамики (control-поток или начало блока).
    void setBand(float freq, float gainDb, float q);
    void setDynamics(float thresholdDb, float ratio, float attackMs,
                     float releaseMs, float kneeDb, float rangeDb, float holdMs);

    // Обработка in-place. key != nullptr — внешний сайдчейн (моно).
    // Что меняет усиление полосы — огибающая входа (или ключа).
    void process(float* L, float* R, int frames, const float* key);

    // Текущее подавление в дБ (для метра GR).
    float grDb() const;

    void reset();
    void destroy();

private:
    void* impl_ = nullptr;   // lsp::dspu::{Sidechain,Compressor,DynamicFilters}
    bool  ready_ = false;
};

} // namespace mixg::dsp::lsp
