// MIX.G — контракт DSP-ядра (kernel descriptor) и generic face.
//
// Идея (по образцу omx-dsp): ядро публикует дескриптор — данные, а не vtable.
// Все ядра запускаются одним и тем же кодом (face), поэтому RT-цикл не ветвится
// по типам: один вызов на блок, никакой виртуальности на сэмпл.
//
// Владение памятью:
//   * состояние ядра (state) выделяет control-сторона (в Plan::state),
//     ядро его только инициализирует и обрабатывает;
//   * дескриптор — статическая константа, живёт всё время работы процесса.
//
// RT-правила: init/reset/set вызываются control- или RT-потоком в начале блока
// (set — из ramp-очереди), process/meter — только RT.
#pragma once

#include "core/Types.h"

namespace mixg {

struct ScParams {
    const float* buffer = nullptr;  // буфер ключа (моно)
    PFrames      frames = 0;
    bool         active = false;
    float        keyFreq = 1000.0f;
    float        keyQ    = 0.7f;
    uint8_t      keyMode = 0;       // 0 = bypass, 1 = BP, 2 = LP, 3 = HP
    float        keyGain = 1.0f;    // линейный gain ключа (dB → лин.), применяется в детекторе
};

struct ParamDesc {
    const char* name;     // контрактное имя ("freq")
    float       min;
    float       max;
    float       def;
    uint8_t     kind;     // 0 = travel (непрерывный), 1 = choice
    uint8_t     log;      // 1 = логарифмическая шкала (для UI)
    const char* unit;
    // Человеческое описание для подсказки в UI (что делает/регулирует).
    // nullptr — подсказка не задана (UI покажет имя+диапазон).
    const char* desc = nullptr;
};

struct MeterDesc {
    const char* name;
    const char* unit;
};

// Описание динамического графика ядра для UI.
//   kind 0 — frequency response (АЧХ): out[] = дБ по лог-частоте [freqMin..freqMax]
//   kind 1 — transfer curve: out[] = выход(дБ) от входа(дБ) [dBMin..dBMax]
//   kind 2 — envelope/gain over time: out[] = значения [0..1] (свежие)
//   kind 3 — spectrum: out[] = дБ (бина от ядра, если есть свой FFT)
struct PlotDesc {
    const char* name;       // "Response", "Transfer", "Envelope"
    uint8_t     kind;       // см. выше
    float       arg0;       // freqMin(Hz) / dBMin / 0
    float       arg1;       // freqMax(Hz) / dBMax / 1
    uint16_t    points;     // сколько значений отдать
};

struct KernelDesc {
    const char* type;            // "eq8", "gate", "comp", "delay", "limiter"
    uint16_t    n_params;
    uint16_t    n_meters;
    uint32_t    state_bytes;     // размер state (выравнивание обеспечивает control)
    const ParamDesc* params;     // n_params элементов, в порядке параметров
    const MeterDesc* meters;     // n_meters элементов

    bool (*init)   (void* state, int sampleRate);
    void (*reset)  (void* state);
    // set: values — n_params значений в user-единицах, bypass — hard-bypass.
    void (*set)    (void* state, const float* values, bool bypass);
    // process: in place, L/R, frames кадров; sc — необязательный sidechain.
    void (*process)(void* state, float* L, float* R, PFrames frames, const ScParams& sc);
    // processMono: моно-вариант; nullptr → вызывать process(buf, buf, ...).
    //
    // Зачем отдельный указатель:
    //   * eq8 держит ДВА Equalizer'а (eqL/eqR) — в моно достаточно одного;
    //   * детекторы gate/comp в моно не должны дважды считать одно и то же;
    //   * меньше поводов для багов L/R (был: comp обрабатывал только L).
    void (*processMono)(void* state, float* buf, PFrames frames, const ScParams& sc);
    int  (*latency)(const void* state);   // задержка ядра в сэмплах
    // meter: readout (дБ и т.п.) по индексу; может быть nullptr.
    float (*meter) (const void* state, int idx);
    // destroy: освободить ресурсы, выделенные init (буферы задержки и т.п.).
    // nullptr — init не выделяет память. Вызывается control-потоком.
    void (*destroy)(void* state);

    // ---- Динамические данные для UI (опционально; nullptr = нет) ----
    // Число графиков и их описания (АЧХ/transfer/envelope/spectrum).
    uint16_t         n_plots;
    const PlotDesc*  plots;
    // Заполнить график idx значениями (points штук) в out[]. Возвращает true.
    // Вызывается из control/UI-потока; не трогает аудио-состояние (кроме чтения).
    bool (*plot)   (const void* state, int idx, float* out, int count);
    // Снимок сырого буфера ядра (волна/спектр). out — до max сэмплов.
    // Возвращает число заполненных. nullptr — нет снапшота.
    int  (*capture)(const void* state, float* out, int max);

    // ---- Загрузка файлов (IR/NAM и т.п.) с control-стороны (опционально) ----
    // kind — подтип (0 = импульс/IR, 1 = NAM-модель); path — путь (UTF-8).
    // Вызывается из control/UI-потока, НЕ из RT: ядро само делает hot-swap
    // (double-buffer + атомарная замена), аудио-поток не блокируется.
    // true — успех. nullptr — ядро не грузит файлы.
    bool (*loadFile)(void* state, int kind, const char* path);
    // Инфо о загруженном файле (архитектура NAM и т.п.) для UI — опционально.
    // Пишет C-строку в out[len], возвращает её длину.
    int  (*fileInfo)(const void* state, int kind, char* out, int cap);
};

// Один экземпляр ядра в плане: дескриптор + принадлежащее планy состояние.
struct Kernel {
    const KernelDesc* desc = nullptr;
    void*             state = nullptr;
    bool              bypass = false;
    int               latencySamples = 0; // кэш на момент компиляции плана

    bool valid() const noexcept { return desc && state; }
};

} // namespace mixg
