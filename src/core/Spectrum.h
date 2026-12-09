// MIX.G — анализатор спектра для UI (RTA).
//
// Два независимых потока данных:
//   * «master» — моно-сумма мастер-выхода (общая картина микса);
//   * «tap»    — моно-сигнал ПОСЛЕ конкретного слота (спектр эквалайзера).
//
// RT только копирует сэмплы в кольцо (lock-free); FFT считает control-поток
// в update(). UI читает готовый снимок без блокировок.
//
// Почему не один анализатор: график эквалайзера должен показывать сигнал
// ИМЕННО его канала. Если открыт EQ на канале 2 — это спектр канала 2 после
// слота, а не мастер.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace mixg {

// Точек в одном снимке (лог-шкала 20 Гц…20 кГц).
// Переопределяется сборкой: -DMIXG_SPECTRUM_BINS=512 (для тестов плотности).
#ifndef MIXG_SPECTRUM_BINS
#define MIXG_SPECTRUM_BINS 256
#endif
constexpr int kSpectrumBins = MIXG_SPECTRUM_BINS;

// Один канал анализа: кольцо + FFT + снимок.
class SpectrumTap final {
public:
    SpectrumTap() = default;
    ~SpectrumTap();
    SpectrumTap(const SpectrumTap&) = delete;
    SpectrumTap& operator=(const SpectrumTap&) = delete;

    bool init(int sampleRate, int fftSize = 2048);
    void destroy();

    // RT: положить блок моно-сигнала. Не блокирует, не аллоцирует.
    void pushBlock(const float* mono, int frames) noexcept;

    // Control: посчитать FFT по новым сэмплам. false — новых данных нет.
    bool update();

    // Копия снимка (дБ, лог-шкала). Возвращает число точек.
    int read(float* dst, int count) const;

    // Сбросить накопленное состояние (при смене источника спектра).
    void clear() noexcept;

    bool ready() const { return ready_; }
    int  fftSize() const { return fftSize_; }

private:
    void* impl_   = nullptr;
    bool  ready_  = false;
    int   fftSize_ = 0;
};

// Набор анализаторов: мастер всегда + «тап» активного эквалайзера.
class SpectrumAnalyzer final {
public:
    SpectrumAnalyzer() = default;
    ~SpectrumAnalyzer();
    SpectrumAnalyzer(const SpectrumAnalyzer&) = delete;
    SpectrumAnalyzer& operator=(const SpectrumAnalyzer&) = delete;

    bool init(int sampleRate);
    void destroy();

    SpectrumTap& master() noexcept { return master_; }
    SpectrumTap& tap()    noexcept { return tap_; }
    const SpectrumTap& master() const noexcept { return master_; }
    const SpectrumTap& tap()    const noexcept { return tap_; }

    // Частотные границы снимка (общие для обоих).
    float freqLow()  const { return lowHz_; }
    float freqHigh() const { return highHz_; }

    bool ready() const { return master_.ready(); }

private:
    SpectrumTap master_;
    SpectrumTap tap_;
    float lowHz_  = 20.0f;
    float highHz_ = 20000.0f;
};

} // namespace mixg
