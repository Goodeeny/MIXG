// MIX.G — параметры запуска аудио-транспорта.
//
// Один общий конфиг для всех транспортов: у PipeWire часть полей (имя
// устройства) не используется — маршрутизацией занимается граф, — но
// rate/период/каналы/приоритет общие.
#pragma once

#include <string>

namespace mixg {

struct TransportConfig {
    // Неиспользуемые (ALSA) — оставлены, чтобы существующий UI/API не сломался.
    std::string pcmIn;
    std::string pcmOut;

    unsigned rate       = 48000;
    unsigned period     = 64;     // кадров на блок (для PipeWire — желаемый quantum)
    unsigned periods    = 3;      // периодов в буфере
    int      inCh       = 0;   // 0 = авто по устройству (channels_max)
    int      outCh      = 0;

    /// Имя узла в графе PipeWire (видно в pw-cli ls / helvum).
    std::string nodeName = "MIX.G";

    /// RT-обвязка: mlockall + (для ALSA) SCHED_FIFO/привязка к ядрам.
    /// PipeWire управляет приоритетами сам — для него только mlock.
    bool        mlock   = true;
    bool        rtPrio  = true;
    int         rtNice  = 80;
    std::string rtCpus;

    /// Какой транспорт создать. "pipewire" | "alsa".
    std::string transport = "pipewire";
};

} // namespace mixg
