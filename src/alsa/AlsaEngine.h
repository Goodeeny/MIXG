// MIX.G — чистый ALSA-движок. Нет JUCE, нет libjack.
// Один RT-поток: pcm_wait → capt_init/capt_chan → callback → play_chan → play_done.
// Всё форматирование устроено так, чтобы в hot-loop не было ветвлений по формату.
#pragma once

#include "core/Types.h"

#include <atomic>
#include <functional>
#include <string>
#include <vector>

// Сырые типы ALSA без подключения asoundlib.h в публичный интерфейс.
extern "C" {
struct _snd_pcm;
typedef struct _snd_pcm snd_pcm_t;
typedef unsigned long snd_pcm_uframes_t;
}

namespace mixg {

class AlsaEngine {
public:
    struct Config {
        std::string pcmIn  = "default";
        std::string pcmOut = "default";
        unsigned    rate   = 48000;
        unsigned    period = 64;     // кадров на блок
        unsigned    periods = 3;     // число периодов в буфере
        int         inCh   = 2;
        int         outCh  = 2;
        bool        capture = true;
        bool        sync   = false;  // snd_pcm_link in/out (одна карта)
    };

    using Callback = std::function<void(const float* const* in, int nIn,
                                        float* const* out, int nOut,
                                        int frames)>;

    AlsaEngine();
    ~AlsaEngine();

    bool open(const Config& cfg, std::string& err);
    void close();
    void start();
    void stop();

    bool isRunning() const noexcept { return running_.load(std::memory_order_relaxed); }

    // Статистика для /api/status.
    struct Stats {
        uint64_t xruns = 0;
        uint64_t blocks = 0;
        uint64_t maxProcUs = 0;
        double   avgProcUs = 0.0;
        double   dspLoadPct = 0.0;
    };
    Stats stats() const noexcept;

    const Config& config() const noexcept { return cfg_; }

    // Установить обработчик. Вызывать ДО start().
    void setCallback(Callback cb) { callback_ = std::move(cb); }

    // Список устройств (для UI/API).
    static std::vector<std::string> enumerateDevices();

private:
    void threadMain();
    bool openPcm();
    void closePcm();
    int  recoverDevice(int err);

    Config cfg_;
    Callback callback_;

    snd_pcm_t* play_ = nullptr;
    snd_pcm_t* capt_ = nullptr;

    unsigned inCh_ = 0;
    unsigned outCh_ = 0;
    snd_pcm_uframes_t period_ = 0;

    // Промежуточные non-interleaved буферы (float).
    std::vector<float*>  inPtr_;
    std::vector<float>   inData_;
    std::vector<float*>  outPtr_;
    std::vector<float>   outData_;

    std::atomic<bool> running_{false};
    std::atomic<bool> quit_{false};

    mutable Stats stats_;
};

} // namespace mixg
