// MIX.G — транспорт на PipeWire (pw_filter).
//
// Один узел в графе PipeWire: N входов и N выходов, DSP-граф крутится в
// RT-потоке PipeWire. Устройства, hotplug, xrun-recovery, передискретизация
// — всё делает PipeWire. Мы только:
//   * создаём узел с аудиопортами 1..N in/out;
//   * в process() собираем сэмплы из input-буферов и зовём callback;
//   * раскладываем выход callback по output-буферам.
//
// Ключевые решения:
//   * Один pw_filter, а не отдельные stream — меньше инстансов в graph,
//     один process() на цикл, всех портов хватает для 18×18.
//   * QoS/latency задерем — PipeWire сам выберет quantum; мы НЕ навязываем
//     период, но читаем фактический из process_buffer и отдаём в Stats.
//   * callback зовётся и в FALLBACK (когда нет соединённых портов), чтобы
//     DSP прогревался и плагинам приходили события — как в ALSA-движке.
#pragma once

#include "transport/AudioTransport.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

extern "C" {
struct spa_io_position;
}

namespace mixg {

class PwTransport final : public AudioTransport {
public:
    struct Config {
        int      inCh      = 18;
        int      outCh     = 18;
        unsigned rate      = 48000;
        std::string nodeName = "MIX.G";
        /// Желаемый quantum (0 — не задавать; PipeWire возьмёт свой).
        unsigned quantum   = 64;
        /// Периоды буфера (для задержки/recovery). 0 — по умолчанию.
        unsigned periods   = 3;

        /// RT-приоритет самого узла (не демона). Демон по умолчанию 88;
        /// узлу имеет смысл дать выше — он единственный, кому важен дедлайн.
        int      rtPrio    = 95;
        /// Прибить RT-поток PipeWire к ядрам ("0,1"). Пусто — не трогать.
        /// Реализуется через CPUAffinity systemd-демона (см. tools/pipewire).
        std::string rtCpus;
    };

    explicit PwTransport(const Config& cfg);
    ~PwTransport() override;

    bool open(std::string& err) override;
    void close() override;
    void start() override;
    void stop()  override;

    bool isRunning() const noexcept override { return running_.load(std::memory_order_relaxed); }
    Stats stats() const noexcept override { return stats_; }
    const char* name() const noexcept override { return "pipewire"; }

    // Коллбеки PipeWire зовут эти методы; публичны, потому что C-callbacks
    // не имеют доступа к private-членам.
    void rtProcess(::spa_io_position* position) noexcept;
    void onState(int old, int state, const char* error);
    void onDestroyed();
    void driverLoop();

private:
    struct Impl;
    Impl* impl_ = nullptr;

    Config cfg_;
    mutable Stats stats_;
    std::atomic<bool> running_{false};
    std::atomic<bool> lost_{false};
};

} // namespace mixg
