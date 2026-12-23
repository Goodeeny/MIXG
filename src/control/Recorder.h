// MIX.G — многоканальный рекордер (WAV на диск).
//
// Запись идёт с буферов плана: мастер L/R (уже после мастер-цепочки, гейна,
// панорамы и лимитера), сабгруппы L/R (после фейдера), FX L/R (после
// фейдера), каналы — с выбранной точки (IN/PRE/POST). Точка съёма — ДО
// выходной матрицы.
//
// РАСКЛАДКА НА ДИСКЕ (одна сессия записи = отдельная папка):
//   <dir>/<YYYYMMDD-HHMMSS>/
//       Master.wav            (стерео, 2 канала)
//       BUS VOX.wav           (стерео)
//       FX 1.wav              (стерео)
//       BASS POST.wav         (стерео/моно)
//       GTR PRE.wav
//
// Каждый источник — отдельный файл: имя файла = имя источника + точка
// (для каналов), дата/время сессии — имя папки. Формат WAV (FLOAT 32-bit).
//
// Поток записи:
//   RT-поток (Plan::run) кладёт блоки выбранных источников в кольцевой
//   буфер (float, без блокировок/аллокаций); фоновый поток-писатель
//   забирает их и пишет файлы (libsndfile, float32).
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "core/Types.h"

namespace mixg {

// Стабильный код источника (хранится в API/UI/сессии).
// Диапазоны НЕ пересекаются:
//   0    — Master L            1    — Master R
//   2    — Bus 1 L             3    — Bus 1 R      ... 2+2b, 3+2b     (до 33)
//   40   — AUX 1 L            41   — AUX 1 R       ... 40+2a, 41+2a   (до 71)
//   80   — FX 1 L             81   — FX 1 R        ... 80+2f, 81+2f   (до 111)
//   120  — CH 1 IN L         121  — CH 1 IN R      (сырой вход до trim/плагинов)
//   120+128 = 248 — CH 1 PRE (после trim+плагинов, до фейдера), +2…
//   248+128 = 376 — CH 1 POST (после фейдера)
// Коды идут парами (L = чётный, R = L+1): пара = стерео-источник → один
// стерео-файл; одиночный код (моно) → моно-файл.
constexpr int kRecMasterL   = 0;
constexpr int kRecMasterR   = 1;
constexpr int kRecBusBase    = 2;
constexpr int kRecAuxBase    = 40;
constexpr int kRecFxBase     = 80;
constexpr int kRecChStep     = 128;          // кодов на один «слой» каналов (64 канала × L/R)
constexpr int kRecChInBase   = 120;
constexpr int kRecChPreBase  = kRecChInBase + kRecChStep;   // 248
constexpr int kRecChPostBase = kRecChPreBase + kRecChStep;  // 376

inline constexpr int recBusL(int b) noexcept { return kRecBusBase + 2 * b; }
inline constexpr int recBusR(int b) noexcept { return kRecBusBase + 2 * b + 1; }
inline constexpr int recAuxL(int a) noexcept { return kRecAuxBase + 2 * a; }
inline constexpr int recAuxR(int a) noexcept { return kRecAuxBase + 2 * a + 1; }
inline constexpr int recFxL(int f)  noexcept { return kRecFxBase + 2 * f; }
inline constexpr int recFxR(int f)  noexcept { return kRecFxBase + 2 * f + 1; }
inline constexpr int recChL(int base, int ch) noexcept { return base + 2 * ch; }
inline constexpr int recChR(int base, int ch) noexcept { return base + 2 * ch + 1; }

// Максимум каналов записи: мастер L/R + 16 шин L/R + 16 AUX L/R + 16 FX L/R
// + 64 канала × 3 точки (IN/PRE/POST) × L/R.
constexpr int kMaxRecChans = 2 + 2 * kMaxBuses + 2 * kMaxAuxes + 2 * kMaxFx
                           + 3 * 2 * kMaxStrips;
// Максимальный код источника (валидация при разборе).
constexpr int kRecMaxCode = kRecChPostBase + 2 * kMaxStrips;

struct RecSource {
    int code = kRecMasterL;   // код источника (см. выше)
    std::string label;        // человекочитаемое имя («Master L», «BASS L POST» …)
};

// Разбор кодов источников → RecSource с подписями по текущей модели.
// Коды, которых нет в модели (неактивные/несуществующие), пропускаются.
std::vector<RecSource> recSourcesFromCodes(const struct EngineModel& m,
                                           const std::vector<int>& codes);

class Recorder {
public:
    Recorder();
    ~Recorder();

    Recorder(const Recorder&)            = delete;
    Recorder& operator=(const Recorder&) = delete;

    // --- Настройка (control-поток) ---
    void setSources(const std::vector<RecSource>& srcs);
    std::vector<RecSource> sources() const;
    void setDir(const std::string& dir);
    std::string dir() const;
    void setSampleRate(int rate) noexcept { sampleRate_.store(rate, std::memory_order_relaxed); }

    // --- Транспорт ---
    bool start(std::string& err);
    void stop();

    bool   recording() const noexcept { return recording_.load(std::memory_order_acquire); }
    double seconds() const noexcept;
    int    framesWritten() const noexcept { return written_.load(std::memory_order_relaxed); }
    int    channels() const noexcept { return channels_.load(std::memory_order_relaxed); }
    /// Папка текущей/последней сессии записи (<dir>/<YYYYMMDD-HHMMSS>).
    std::string sessionDir() const;
    /// Главный файл сессии (первый по порядку источников) — для совместимости.
    std::string fileName() const;
    /// Файлы последней/текущей сессии: имя файла (без пути) + число каналов WAV.
    struct OutInfo { std::string path; std::string name; int channels = 0; };
    std::vector<OutInfo> files() const;
    std::string lastError() const;

    // --- RT-сторона ---
    // Нужно ли RT копить блоки (recording && есть источники).
    bool rtActive() const noexcept { return active_.load(std::memory_order_acquire); }
    // Коды источников в порядке каналов кольца (не меняются во время записи).
    std::vector<int> sourceCodes() const;
    /// Коды источников в caller-массив (без аллокаций): возвращает число.
    int sourceCodesInto(int* dst, int cap) const noexcept;
    // Записать блок: chans[c] — буфер c-го канала кольца, frames — кадров.
    // RT-safe: без блокировок/аллокаций (при переполнении кольца блок
    // отбрасывается — растёт счётчик overflows).
    void pushRT(const float* const* chans, int nCh, int frames) noexcept;

    uint64_t overflows() const noexcept { return overflows_.load(std::memory_order_relaxed); }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    std::atomic<bool> recording_{false};
    std::atomic<bool> active_{false};
    std::atomic<int>  channels_{0};
    std::atomic<int>  written_{0};
    std::atomic<int>  sampleRate_{48000};
    std::atomic<uint64_t> overflows_{0};
    std::vector<int>  codes_;            // во время записи не меняется
    mutable std::mutex cfgMtx_;
};

} // namespace mixg
