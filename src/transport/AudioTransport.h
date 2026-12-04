// MIX.G — интерфейс аудио-транспорта.
//
// Один RT-поток, один callback: транспорт обязан только вовремя позвать
// callback_ ровно на кадров периода, дать ему входные буферы (или null) и
// забрать выходные. Всё остальное — DSP, граф, параметры — не знает, что
// под ним: PipeWire, ALSA, что угодно.
//
// Контракт callback'а (как в Ardour AudioBackend):
//   * вызывается из RT-потока, SCHED_FIFO;
//   * никаких аллокаций, блокировок, syscall'ов внутри обработчика;
//   * in[c] == nullptr допустим (вход не подключён) — обработчик обязан
//     заменить его тишиной;
//   * out[c] заполняются целиком на frames кадров.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace mixg {

class AudioTransport {
public:
    using Callback = std::function<void(const float* const* in, int nIn,
                                        float* const* out, int nOut,
                                        int frames)>;

    /// Общая статистика для /api/status. Поля одинаковы у всех транспортов,
    /// чтобы UI не знал, какой транспорт активен.
    struct Stats {
        uint64_t xruns       = 0;
        uint64_t blocks      = 0;
        uint64_t maxProcUs   = 0;
        uint64_t maxWakeUs   = 0;
        double   avgWakeUs   = 0.0;
        double   avgProcUs   = 0.0;
        double   dspLoadPct  = 0.0;
        uint64_t reconnects  = 0;
        bool     deviceLost  = false;
    };

    virtual ~AudioTransport() = default;

    /// Открыть транспорт. false → err содержит причину.
    virtual bool open(std::string& err) = 0;
    virtual void close() = 0;
    virtual void start() = 0;
    virtual void stop()  = 0;

    virtual bool isRunning() const noexcept = 0;
    virtual Stats stats() const noexcept = 0;

    /// Человекочитаемое имя транспорта для лога/UI: "pipewire", "alsa".
    virtual const char* name() const noexcept = 0;

    /// Подключить обработчик. Вызывать ДО start(); во время работы не менять.
    void setCallback(Callback cb) { callback_ = std::move(cb); }

protected:
    Callback callback_;
};

} // namespace mixg
