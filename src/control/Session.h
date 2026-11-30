// MIX.G — control-слой: владеет EngineModel, компилирует и публикует Plan.
//
// Инварианты:
//   * RT-поток видит только атомарный указатель live_;
//   * любой старый Plan освобождается через DeferredFree на control-потоке;
//   * ctrl-поток пересобирает план, когда модель помечена dirty.
#pragma once

#include "alsa/AlsaEngine.h"
#include "core/DeferredFree.h"
#include "plan/Model.h"
#include "plan/Plan.h"
#include "plan/PlanCompiler.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace mixg {

class Session {
public:
    Session();
    ~Session();

    Session(const Session&)            = delete;
    Session& operator=(const Session&) = delete;

    EngineModel& model() noexcept { return model_; }
    AlsaEngine&  engine() noexcept { return engine_; }
    const Plan*  plan() const noexcept { return live_.load(std::memory_order_acquire); }

    // Открыть устройство и собрать первый план. Возвращает false и текст ошибки.
    bool openDevice(const AlsaEngine::Config& cfg, std::string& err);

    void startEngine();
    void stopEngine();

    // Пометить модель изменённой (структурно или параметрически).
    // Безопасно вызывать из HTTP-потока.
    void touch() noexcept { dirty_.store(true, std::memory_order_release); }

    // Жизненный цикл ctrl-потока.
    void startControlLoop();
    void stopControlLoop();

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
        double   dspLoadPct    = 0.0;
        uint64_t planRevision  = 0;
        size_t   deferredPlans = 0;
    };
    Status status() const;

private:
    bool        recompileLocked(std::string& err);
    void        rtCallback(const float* const* in, int nIn,
                           float* const* out, int nOut, int frames);
    void        controlLoop();

    EngineModel  model_;
    AlsaEngine   engine_;
    PlanCompiler compiler_;
    DeferredFree deferred_;

    mutable std::mutex pubMtx_;          // сериализует компиляцию и публикацию
    std::atomic<Plan*> live_{nullptr};   // виден RT
    EngineModel    pendingModel_{};      // не используется в v1, оставлено под future

    std::atomic<bool> dirty_{true};
    std::atomic<bool> emit_{false};      // публиковать ли звук в RT

    std::thread       ctrlThread_;
    std::atomic<bool> ctrlQuit_{false};
};

} // namespace mixg
