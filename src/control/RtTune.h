// MIX.G — автоматическое применение RT-тюнинга стенда при запуске движка.
//
// То же, что делает tools/rt_tune.sh, но из самого движка (main.cpp) —
// чтобы запуск приложения сразу давал ноль xrun на малых блоках:
//   1. IRQ affinity: все IRQ на control-ядра (не isolcpus), USB-аудио
//      (xhci_hcd / snd_usb) — на RT-ядра (isolcpus);
//   2. sched_rt_runtime_us = -1, watchdog = 0;
//   3. governor = performance, C-states disable = 1;
//   4. удержание /dev/cpu_dma_latency = 0 (в потоке-холдере, пока жив процесс).
//
// Права: нужен root (или CAP_SYS_NICE / запись в /proc, /sys). Если процесс
// запущен без прав — функция ничего не пишет в систему, возвращает false
// и пишет одну строку в stderr (тюнинг можно применить через
// `sudo sh tools/rt_tune.sh` или `sudo ./build/mixg ...`).
//
// Все шаги идемпотентны и «best effort»: отсутствие cpufreq/cpuidle/irq-файлов
// на другом железе — не ошибка.
#pragma once

#include <string>

namespace mixg {

struct RtTuneResult {
    bool applied    = false;   // что-то реально применили
    bool needRoot   = false;   // не хватает прав (ничего не трогали)
    bool alreadyOk  = false;   // тюнинг уже был применён ранее
    std::string note;
};

// Применить RT-тюнинг (если есть права). silent=true — не печатать в stderr
// при отсутствии прав (вызывающий сам сообщит). Удержание cpu_dma_latency
// запускается один раз на процесс и живёт до выхода (поток-демон).
RtTuneResult applyRtTune(bool silent = false);

} // namespace mixg
