// MIX.G — многоканальный файловый плеер (control-сторона + RT-кольца).
//
// Источник звука для виртуальных входов: канал канала-стрипа можно назначить
// на вход «плеер: канал k» — physInput = kPlayerInBase + k (см. Types.h).
// Файл декодируется целиком в control-потоке в float-буферы по каналам
// (libsndfile → float, тот же порядок каналов, что в файле), а RT просто
// читает из них по позиции: никаких блокировок и аллокаций в RT.
//
// Смена файла в RT: control публикует новый «снимок» атомарным указателем
// (std::shared_ptr с atomic_load/atomic_store), старый живёт, пока RT держит
// копию. Позиция/транспорт — атомики. Передискретизация — линейная при
// несовпадении частоты файла и движка (качеству хватает, плеер — не мастер).
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace mixg {

constexpr int kPlayerMaxChannels = 32;
constexpr int kPlayerWaveBins    = 512;   // точек формы волны на канал
constexpr int kPlayerInBase      = 1000;   // physInput = kPlayerInBase + канал файла
constexpr int kPlayerInLimit     = kPlayerInBase + kPlayerMaxChannels;

struct PlayerBuffer {
    int    channels  = 0;
    int    frames    = 0;            // кадров в файле
    int    rate      = 48000;        // частота файла
    std::vector<float> data;         // interleaved: [frame * channels + ch]
    // Пики формы волны для UI: по kPlayerWaveBins точек на канал (max |x|).
    std::vector<std::vector<float>> peaks;   // [channels][kPlayerWaveBins], 0..1
};

class Player {
public:
    Player()
        : buf_(std::make_shared<PlayerBuffer>()) {}

    /// Загрузить файл (WAV/AIFF/FLAC/OGG/…). Потокобезопасно (control-поток).
    /// false — ошибка (текст в err). При успехе позиция = 0, состояние — пауза.
    bool load(const std::string& path, std::string& err);

    /// Освободить буфер (плеер «пуст»).
    void unload();

    /// Управление транспортом (control-поток; RT их только читает).
    void play()  noexcept { playing_.store(true,  std::memory_order_release); }
    void pause() noexcept { playing_.store(false, std::memory_order_release); }
    void stop()  noexcept {
        playing_.store(false, std::memory_order_release);
        pos_.store(0, std::memory_order_release);
    }
    void seek(int frame) noexcept;
    void setLoop(bool on) noexcept { loop_.store(on, std::memory_order_relaxed); }

    bool   playing() const noexcept { return playing_.load(std::memory_order_acquire); }
    bool   loop()    const noexcept { return loop_.load(std::memory_order_relaxed); }
    int    position() const noexcept { return static_cast<int>(pos_.load(std::memory_order_relaxed) >> kFracBits); }
    const PlayerBuffer* snapshot() const noexcept {
        std::shared_ptr<const PlayerBuffer> p =
            std::atomic_load_explicit(&constBuf_, std::memory_order_acquire);
        return p.get();   // жив, пока control не подменит указатель (см. load)
    }
    int    channels() const noexcept { return channels_.load(std::memory_order_relaxed); }
    int    frames()   const noexcept { return frames_.load(std::memory_order_relaxed); }
    int    rate()     const noexcept { return rate_.load(std::memory_order_relaxed); }
    std::string name() const;

    /// Выдача блока в RT: дописать `frames` кадров каналов плеера.
    /// dst[c] — буфер канала c (c < channels()), куда ПЕРЕЗАПИСЫВАЮТСЯ значения.
    /// Возвращает true, если играет (есть данные; при конце — последний блок
    /// дополняется нулями). RT-safe: без блокировок/аллокаций.
    bool render(int frames, float* const* dst, int channels) noexcept;

    /// Пики формы волны текущего файла (kPlayerWaveBins точек на канал).
    /// Копия под загрузкой control-потока: возвращает по ссылке через буфер.
    const std::vector<std::vector<float>>& waveform() const {
        static const std::vector<std::vector<float>> kEmpty;
        if (!buf_) return kEmpty;
        return buf_->peaks;
    }
    int waveformBins() const noexcept { return kPlayerWaveBins; }

    /// Частота движка (задаёт control/API перед рендером).
    void setEngineRate(int rate) noexcept { engineRate_.store(rate, std::memory_order_relaxed); }
    int  engineRate() const noexcept { return engineRate_.load(std::memory_order_relaxed); }

private:
    // «Текущий» буфер: control подменяет под мьютексом, RT читает снапшот
    // под atomic_load. Держим также владеющий shared_ptr (buf_) — любой
    // уже взятый RT указатель остаётся валидным до конца блока.
    mutable std::shared_ptr<const PlayerBuffer> constBuf_;
    std::shared_ptr<PlayerBuffer> buf_;

    std::atomic<bool>     playing_{false};
    std::atomic<bool>     loop_{false};
    // Позиция в кадрах ФАЙЛА, фиксированная точка 32.32: RT читает и пишет
    // единственный атомик (линейная интерполяция при ресемплинге).
    static constexpr int kFracBits = 32;
    static constexpr double kFracOne = 4294967296.0;   // 2^32
    std::atomic<int64_t>  pos_{0};
    std::atomic<int>      engineRate_{48000};
    std::atomic<int>      channels_{0};
    std::atomic<int>      frames_{0};
    std::atomic<int>      rate_{0};
    std::string           name_;             // только control-поток

    bool loadLocked(const std::string& path, std::string& err);
    void unloadInternal();
};

} // namespace mixg
