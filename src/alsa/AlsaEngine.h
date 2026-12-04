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
typedef long snd_pcm_sframes_t;
}

namespace mixg {

class AlsaEngine {
public:
    struct Config {
        std::string pcmIn  = "default";
        std::string pcmOut = "default";
        unsigned    rate   = 48000;
        unsigned    period = 64;     // кадров на блок
        unsigned    periods = 3;     // периодов в буфере: 3 × 64 = 2.7 ms запаса
                                     // (2 — тонко, 4 — лишняя латентность)
        int         inCh   = 2;
        int         outCh  = 2;
        bool        capture = true;
        bool        sync   = false;  // snd_pcm_link in/out (одна карта)

        /// true — открыть устройство напрямую (hw:), без plug-слоя,
        /// только если оно само умеет FLOAT non-interleaved и нужный период.
        /// Иначе — plug-слой (default/plughw) с собственным конвертером.
        bool        direct = true;

        /// RT-обвязка (Этап 1 концепта):
        ///   • mlockall(MCL_CURRENT|MCL_FUTURE) — без page faults в горячем пути;
        ///   • SCHED_FIFO на аудио-потоке — без вытеснения обычными задачами.
        bool        mlock   = true;   // блокировка памяти процесса
        bool        rtPrio  = true;   // SCHED_FIFO для audio-потока
        int         rtNice  = 80;     // SCHED_FIFO приоритет (80–90 рекомендация)

        /// Привязка RT-потока к ядрам (список CPU через запятую, пусто — не
        /// привязывать). Пример: "2,3".
        std::string rtCpus;

        /// Список CPU, на которых разрешены ALSA-стримы ("2,3").
        std::string irqCpus;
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
        // Худшее время ОТ ПРОБУЖДЕНИЯ до конца записи (read+DSP+write).
        // Растёт от jitter'а прерываний, а не от DSP — именно оно даёт xrun,
        // когда превышает budget = period/rate.
        uint64_t maxWakeUs = 0;
        // Диагностика потока входных блоков: сколько раз интервал между
        // блоками был больше 2 и 20 периодов (реальный «пропуск» источника),
        // и максимальный интервал.
        uint64_t late2x = 0;
        uint64_t late20x = 0;
        uint64_t maxGapUs = 0;
        double   avgWakeUs = 0.0;
        double   avgProcUs = 0.0;
        double   dspLoadPct = 0.0;
        uint64_t reconnects = 0;     // автопереоткрытий после потери устройства
        bool     deviceLost = false; // прямо сейчас устройство недоступно
    };
    Stats stats() const noexcept;

    /// Устройство потеряно и цикл пытается переоткрыть его (для UI).
    bool deviceLost() const noexcept { return deviceLost_.load(std::memory_order_relaxed); }

    const Config& config() const noexcept { return cfg_; }

    // Установить обработчик. Вызывать ДО start().
    void setCallback(Callback cb) { callback_ = std::move(cb); }

    // Список устройств (для UI/API).
    static std::vector<std::string> enumerateDevices();

private:
    void threadMain();
    bool openPcm();

    /// Открыть одно направление. На успех выставляет хэндл, фактическое число
    /// каналов/период и режим конвертации кадров.
    bool openStream(snd_pcm_t*& pcm, const std::string& name, unsigned rate,
                    bool playback, unsigned& ch, snd_pcm_uframes_t& period,
                    bool& convertFrames);

    void closePcm();
    void allocateBuffers();
    int  recoverDevice(int err);

    // Zero-copy через mmap-area (non-interleaved): один area на канал.
    // Возвращают число кадров или <0 (код ошибки ALSA).
    snd_pcm_sframes_t mmapRead(snd_pcm_t* pcm, float* const* dst, unsigned ch, snd_pcm_uframes_t n);
    snd_pcm_sframes_t mmapWrite(snd_pcm_t* pcm, float* const* src, unsigned ch, snd_pcm_uframes_t n);

    /// Закрыть мёртвые хэндлы и помечать устройство потерянным.
    void markLost();
    /// Попытаться открыть заново; true — удалось.
    bool tryReopen();

    Config cfg_;
    Callback callback_;

    snd_pcm_t* play_ = nullptr;
    snd_pcm_t* capt_ = nullptr;

    unsigned inCh_ = 0;
    unsigned outCh_ = 0;
    snd_pcm_uframes_t period_ = 0;     // фактический период ВЫХОДА (тахт RT)
    snd_pcm_uframes_t inPeriod_ = 0;   // фактический период ВХОДА

    // true — девайс не умеет FLOAT/period напрямую: за один цикл читается и
    // пишется меньше/больше кадров, чем period_ (packed float-слой между ними).
    bool inConvert_ = false;
    bool outConvert_ = false;

    // true — поток открыт с SND_PCM_ACCESS_MMAP_NONINTERLEAVED: RT-цикл
    // использует mmap_begin/commit (zero-copy, без syscall чтения/записи).
    bool inMmap_  = false;
    bool outMmap_ = false;

    // Промежуточные non-interleaved буферы (float).
    std::vector<float*>  inPtr_;
    std::vector<float>   inData_;
    std::vector<float*>  outPtr_;
    std::vector<float>   outData_;

    // Слой на время чтения/записи в устройство, когда его период больше
    // периода RT-обработки (plug-слой: 96 vs 1024).
    std::vector<float*>  inStagePtr_;
    std::vector<float>   inStaging_;
    std::vector<float*>  outStagePtr_;
    std::vector<float>   outStaging_;

    std::atomic<bool> running_{false};
    std::atomic<bool> quit_{false};
    std::atomic<bool> deviceLost_{false};

    mutable Stats stats_;
};

} // namespace mixg
