// MIX.G — control-слой: владеет EngineModel, компилирует и публикует Plan.
//
// Инварианты:
//   * RT-поток видит только атомарный указатель live_;
//   * любой старый Plan освобождается через DeferredFree на control-потоке;
//   * ctrl-поток пересобирает план только по структурным изменениям;
//   * параметры (фейдер/панорама/mute) пишутся прямо в атомики плана.
#pragma once

#include "transport/AudioTransport.h"
#include "transport/TransportConfig.h"
#include "control/Player.h"
#include "control/Recorder.h"
#include "plan/KernelRegistry.h"
#include "core/DeferredFree.h"
#include "core/Spectrum.h"
#include "plan/Model.h"
#include "plan/Plan.h"
#include "plan/PlanCompiler.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace mixg {

class Session {
public:
    Session();
    ~Session();

    Session(const Session&)            = delete;
    Session& operator=(const Session&) = delete;

    EngineModel& model() noexcept { return model_; }

    // Доступ к слотам любой сущности по единому kind ('strip'|'bus'|'aux'|'fx').
    // Возвращает nullptr, если такой сущности нет — API отвечает 400.
    struct SlotRef {
        ModelArray<SlotModel, kMaxSlots>* slots = nullptr;
        std::atomic<uint8_t>*             count = nullptr;
    };
    SlotRef slotRef(const std::string& kind, int index) noexcept;
    // Позиция модельного слота в плотной цепочке (chain) или -1 (пустой слот).
    int chainIndexForSlot(const std::string& kind, int ch, int slot) noexcept;
    TransportConfig& transportConfig() noexcept { return tcfg_; }
    AudioTransport& engine() noexcept { return *transport_; }
    const Plan*  plan() const noexcept { return live_.load(std::memory_order_acquire); }
    /// Многоканальный файловый плеер: виртуальные входы
    /// physInput = kPlayerInBase + канал файла (лишние каналы — тишина).
    Player& player() noexcept { return player_; }
    const Player& player() const noexcept { return player_; }
    /// Многоканальный рекордер (WAV на диск): источники — буферы плана.
    Recorder& recorder() noexcept { return recorder_; }
    const Recorder& recorder() const noexcept { return recorder_; }
    /// Записать блок рекордеру (вызывается из RT-потока после мастеринга,
    /// до выходной матрицы). in/nIn — указатели входов блока (для IN-источников
    /// каналов); буферы PRE/POST и шин берутся из плана p.
    void recordBlock(const Plan& p, const float* const* in, int nIn, int frames) noexcept;
    /// Обновить RT-копию кодов источников записи (control-поток; ДО start).
    void recorderSyncCodes();
    /// План для записи fast-path параметров (атомики узлов). Структура
    /// плана неизменна — менять можно только поля-атомики узлов.
    Plan*        planForWrite() noexcept { return live_.load(std::memory_order_acquire); }

    /// Состояние CLAP-плагина в слоте как base64 (пусто — не CLAP/не загружен).
    /// kind: "strip"|"bus"|"aux"|"fx".
    std::string pluginStateBase64(const std::string& kind, int ch, int slot) const;
    /// Применить состояние к загруженному плагину; false — не получилось.
    bool setPluginStateBase64(const std::string& kind, int ch, int slot,
                              const std::string& b64);
    /// Цепочка узла по kind/ch для работы с плагинами (nullptr — нет такого).
    ChainNode* chainOf(const std::string& kind, int ch) noexcept;

    // Открыть устройство и собрать первый план. Возвращает false и текст ошибки.
    bool openDevice(const TransportConfig& cfg, std::string& err);

    // Убедиться, что физических выходов в модели не меньше outCh: недостающие
    // добиваются (свой патч существующих сохраняется). Вызывается при открытии
    // устройства и после загрузки сцены (сцена хранит только свой патч).
    void ensureOutputsForDevice(int outCh);

    void startEngine();
    void stopEngine();

    // Жизненный цикл ctrl-потока.
    void startControlLoop();
    void stopControlLoop();

    // Структурные изменения: пометить план к пересборке.
    // Параметры (фейдер, панорама, mute) сюда НЕ идут — см. trySetParam.
    void requestRecompile() noexcept {
        recompileRequested_ = true;
        dirty_.store(true, std::memory_order_release);
    }

    // Fast-path: записать параметр в опубликованный план (или в модель, если
    // плана ещё нет). Возвращает false, если параметр неизвестен.
    bool trySetStripParam(int ch, const std::string& name, float v) noexcept;
    bool trySetBusParam(int bus, const std::string& name, float v) noexcept;
    bool trySetAuxParam(int aux, const std::string& name, float v) noexcept;
    bool trySetFxParam(int fx, const std::string& name, float v) noexcept;
    bool trySetMasterParam(const std::string& name, float v) noexcept;

    // Пересчитать битмаску мьют-групп из модели (mute любого участника
    // глушит всю группу) и записать в план. Вызывается при mute/muteGroup.
    void recountMuteGroups() noexcept;

    // Патчинг каналов текущего трека плеера (канал файла → канал микшера).
    // Хранится индивидуально для трека в файле пиков (.pk), см. Player.
    // currentPlayerPatchOf() — что сейчас назначено в модели для каналов
    // файла (stripId / -1 / -2); restorePlayerPatch() — применить сохранённый
    // патчинг текущего трека к модели (true — модель изменилась).
    std::vector<int> currentPlayerPatchOf() const;
    bool restorePlayerPatch();

    // Метры и клипы для UI (RT уже положил их в атомики плана).
    float masterMeterDb() const noexcept;
    void  clearClips() noexcept;

    // Диагностика: пик каждого входа до обработки (линейный 0..1).
    std::vector<float> inputPeaks() const;

    // Статистика для API.
    struct Status {
        bool     running       = false;
        std::string deviceIn;
        std::string deviceOut;
        unsigned period        = 0;
        unsigned rate          = 0;
        int      inCh          = 0;
        int      outCh         = 0;
        uint64_t xruns         = 0;
        double   avgProcUs     = 0.0;
        uint64_t maxProcUs     = 0;
        // Полное время блока wake→write (с snd_pcm_wait), а не только DSP.
        double   avgWakeUs     = 0.0;
        uint64_t maxWakeUs     = 0;
        // Реальные «пропуски» источника: интервал между блоками >2 и >20
        // периодов, максимальный интервал.
        uint64_t late2x        = 0;
        uint64_t late20x       = 0;
        uint64_t maxGapUs      = 0;
        double   dspLoadPct    = 0.0;
        uint64_t planRevision  = 0;
        int      latencySamples = 0;   // суммарная PDC-задержка плана, сэмплы
        size_t   deferredPlans = 0;
        uint64_t reconnects    = 0;      // сколько раз движок сам переоткрыл устройство
        bool     deviceLost    = false;  // устройство недоступно, идёт ожидание
    };
    Status status() const;

private:
    bool        recompileLocked(std::string& err);
    void        restorePlayerPatchIfTrackChanged();
    // Трек, для которого патчинг уже восстановлен в control-loop
    // (главная ловушка бесшовного авто-перехода: трек меняет RT-поток).
    int         lastPatchIdx_ = -2;
    std::string lastPatchPath_;
    void        rtCallback(const float* const* in, int nIn,
                           float* const* out, int nOut, int frames);
    void        startPendingFade() noexcept;
    void        crossfadeChunk(const float* const* in, int nIn,
                               float* const* out, int nOut, int n) noexcept;
    void        pushSpectrum(Plan& p, int frames) noexcept;
    void        controlLoop();
    // Входы для Plan::run: устройство [0..nIn-1] + каналы плеера [kPlayerInBase..].
    // Заполняет dst (control-alloc, kPlayerInLimit элементов) и возвращает число.
    int         buildInputs(const float* const* devIn, int nIn, int frames,
                            std::vector<const float*>& dst) noexcept;

public:
    // Включить/выключить спектр ПОСЛЕ слота. ch < 0 — выключить.
    // Управляет тапом узла плана (fast-path: без пересборки), и
    // переключает анализатор на tap-вход.
    bool setSpectrumTap(const std::string& kind, int ch, int slot);
    // Сброс тапа (UI закрыл эквалайзер).
    void clearSpectrumTap();

    // Подписчик спектра (SSE/REST): пока есть хотя бы один — RT копит блоки
    // в кольцо, а control-loop считает FFT не чаще ~20 Гц. Нет подписчиков —
    // FFT НЕ считается и RT не копирует (экономим CPU). Возвращает новое число.
    int  spectrumSubscribe()   noexcept { return ++spectrumSubs_; }
    int  spectrumUnsubscribe() noexcept { int v = --spectrumSubs_; return v < 0 ? (spectrumSubs_ = 0) : v; }

    // Применить параметры модели к опубликованному плану без пересборки.
    // Дёшево: только атомарные записи + desc->set() для нативных ядер.
    void applyFastPath();

private:
    int deviceOutCh_ = 0;   // сколько выходных каналов у открытого устройства
    EngineModel  model_;
    Player       player_;
    Recorder     recorder_;
    // Коды источников записи (RT-чтение без мьютекса): фиксированный массив
    // + атомарный счётчик. Control-поток заполняет массив ДО start() и только
    // потом поднимает счётчик (release) — RT читает (acquire) без гонок.
    int recCodesArr_[kMaxRecChans]{};
    std::atomic<int> recCodesCount_{0};
    std::vector<int> recCodesScratch_;
    AudioTransport* transport_ = nullptr;
    TransportConfig tcfg_;
    PlanCompiler compiler_;
    DeferredFree deferred_;

    mutable std::mutex pubMtx_;          // сериализует компиляцию и публикацию
    std::atomic<Plan*> live_{nullptr};   // виден RT
    EngineModel    pendingModel_{};      // не используется в v1, оставлено под future

    mutable std::mutex paramMtx_;        // сериализует fast-path записи (API-потоки)
    bool recompileRequested_ = false;

    std::atomic<bool> dirty_{true};
    std::atomic<bool> emit_{false};      // публиковать ли звук в RT

    std::thread       ctrlThread_;
    std::atomic<bool> ctrlQuit_{false};

    // Диагностика: пик каждого входа до обработки (RT пишет, API читает).
    std::atomic<float> inPeak_[kMaxDevIn]{};
    std::atomic<int>   inPeakCount_{0};

    // --- Кроссфейд при смене плана (вставка/замена плагина и т.п.) ---
    // RT держит прежний план и плавно гасит его звук, новый — вводит.
    // Старый план жив grace (DeferredFree) — один блок фейда безопасен.
    Plan* xfLast_ = nullptr;   // план, который RT исполнял в прошлый раз
    Plan* xfPrev_ = nullptr;   // прежний план, который сейчас догоняет
    Plan* xfPending_ = nullptr; // план, ждущий окончания текущего фейда
    int   xfLeft_ = 0;         // сколько сэмплов осталось фейда
    int   xfTotal_ = 1;        // полная длина фейда (сэмплов)
    // Скретч для выхода старого плана (kMaxDevOut × maxFrames), control-alloc.
    std::unique_ptr<float[]> xfScratch_;
    int   xfScratchFrames_ = 0;
    int   xfScratchOut_ = 0;

    // Скретч RT под плеер: kPlayerMaxChannels × maxPlayerFrames_.
    std::unique_ptr<float[]> plBuf_;
    int   maxPlayerFrames_ = 64;
    std::vector<const float*> inAll_;    // входы текущего блока (device + player)
    std::vector<const float*> inPart_;   // входы части блока (крупный блок)

public:
    // Анализатор спектра мастер-выхода (для UI). RT только копирует
    // блок в кольцо; FFT считает control-loop / запрос UI.
    SpectrumAnalyzer& spectrum() noexcept { return spectrum_; }
    const SpectrumAnalyzer& spectrum() const noexcept { return spectrum_; }

private:
    SpectrumAnalyzer spectrum_;
    // Канал и слот, чей тап сейчас копируется в анализатор (−1 = выключен).
    std::atomic<int> tapCh_{-1};
    std::atomic<int> tapSlot_{-1};
    // Вид источника тапа: 0 = нет, 1 = strip, 2 = bus, 3 = aux, 4 = fx.
    // Нужен, т.к. индекс ch общий для разных коллекций (стрип/шина/...).
    std::atomic<int> tapKind_{0};
    // Число активных подписчиков спектра (SSE/REST). 0 — FFT не считается.
    std::atomic<int> spectrumSubs_{0};
    // Время последнего FFT-обновления (control-loop) — ограничение ~20 Гц.
    std::chrono::steady_clock::time_point lastFft_{};
};

} // namespace mixg
