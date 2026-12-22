// MIX.G — многоканальный файловый плеер (потоковое декодирование + очередь треков).
//
// Источник звука для виртуальных входов: на канал стрипа можно назначить вход
// «плеер: канал k» — physInput = kPlayerInBase + k (см. Types.h).
//
// ПОТОКОВОЕ ЧТЕНИЕ (без полной загрузки перед стартом):
//   * load() читает ТОЛЬКО заголовок (libsndfile) → каналы/частота/кадры
//     известны сразу, воспроизведение стартует немедленно;
//   * фоновый поток-декодер читает файл блоками и кладёт кадры в КОЛЬЦО
//     (один писатель — декодер, один читатель — RT; в RT никаких блокировок):
//     когда кольцо заполнено, декодер ждёт, пока читатель освободит место;
//   * RT читает то, что уже декодировано; недогруженное — тишина, позиция
//     при этом стоит (ждём данные).
//
// БЕСШОВНАЯ СМЕНА ТРЕКА: у плеера есть очередь «текущий → следующий».
// Декодер, дочитав текущий трек, сразу декодирует следующий в ТО ЖЕ кольцо и
// публикует переключение. RT, дойдя до конца текущего трека, применяет его
// и продолжает с первого кадра следующего — без паузы и без пересборки плана.
//
// Позиция/транспорт — атомики. Ресемплинг — линейный при несовпадении частоты
// файла и движка (плеер — не мастер: качеству достаточно).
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

// Кадров в кольце: 2^18 = 262144 (≈5.5 c @48k; 32 кан. × 4 б = 32 МБ).
constexpr int kPlayerRingFrames  = 1 << 18;

class Player {
public:
    /// Трек плейлиста (для режима «плейлист в памяти»).
    struct PlayerTrack {
        std::string path;
        int  index = -1;      // индекс в списке плейлиста (для UI)
        bool autoPlay = false; // при автопереходе на этот трек — продолжать играть
    };

    Player();
    ~Player();

    Player(const Player&)            = delete;
    Player& operator=(const Player&) = delete;

    /// Загрузить файл (WAV/AIFF/FLAC/OGG/…). Потокобезопасно (control-поток).
    /// Читает ТОЛЬКО заголовок; декодирование в кольцо идёт в фоне.
    /// false — ошибка (текст в err). При успехе позиция = 0, состояние — пауза.
    bool load(const std::string& path, std::string& err);

    /// Как load, но сразу ставит воспроизведение (переход на трек из плейлиста).
    bool loadAndPlay(const std::string& path, std::string& err);

    /// Очередь: следующий файл, который декодер начнёт декодировать сразу после
    /// текущего (в то же кольцо). nextIndex — его индекс в плейлисте для UI
    /// (-1 — нет). Пустой путь — снять следующий.
    void setNextTrack(const std::string& path, int nextIndex = -1);
    void clearNextTrack();

    /// Очередь треков плейлиста (цепочка бесшовных переключений): пары
    /// (путь, индекс). Первый — следующий после текущего; после переключения
    /// декодер берёт следующий и т.д. Пустой список — снять очередь.
    struct QueuedTrack { std::string path; int index = -1; };
    void setQueue(std::vector<QueuedTrack> tracks);

    /// Освободить буфер (плеер «пуст»).
    void unload();

    // --- Режим «плейлист в памяти» -------------------------------------
    // Треки плейлиста декодируются целиком в RAM фоновым потоком; RT читает
    // готовые буферы (без кольца/диска), переходы — по autoPlay следующего
    // трека. Уже декодированные треки (тот же путь) переиспользуются при
    // перезагрузке плейлиста.

    /// Заменить плейлист в памяти. Первый валидный трек — текущий (поз. 0,
    /// пауза). Пустой список = выйти из режима плейлиста.
    void loadPlaylistInMemory(const std::vector<PlayerTrack>& tracks);

    /// Выбрать трек по индексу списка (idx в векторе, как передан в
    /// loadPlaylistInMemory). Позиция 0. false — нет такого/битый.
    bool selectPlaylistTrack(int idx);

    /// Выйти из режима плейлиста (выгрузить всё из памяти).
    void unloadPlaylistInMemory() noexcept;

    bool inPlaylistMode() const noexcept;
    int  playlistCount() const noexcept;       // всего слотов
    int  playlistReadyCount() const noexcept;  // декодировано
    int  playlistIndex() const noexcept;       // текущий индекс списка (-1)
    /// Текущий трек из плейлиста ещё не декодирован (ждём)?
    bool waitingForTrack() const noexcept;

    /// Управление транспортом (control-поток; RT их только читает).
    void play()  noexcept;
    void pause() noexcept;
    void stop()  noexcept;
    void seek(int frame) noexcept;
    void setLoop(bool on) noexcept;

    bool   playing() const noexcept { return playing_.load(std::memory_order_acquire); }
    bool   loop()    const noexcept { return loop_.load(std::memory_order_relaxed); }
    int    position() const noexcept {
        return segBase_.load(std::memory_order_relaxed) +
               static_cast<int>(pos_.load(std::memory_order_relaxed) >> kFracBits);
    }
    int    channels() const noexcept { return channels_.load(std::memory_order_relaxed); }
    int    frames()   const noexcept { return frames_.load(std::memory_order_relaxed); }
    int    rate()     const noexcept { return rate_.load(std::memory_order_relaxed); }
    std::string name() const;

    /// Следующий трек очереди (пусто — нет) и его индекс для UI (-1 — нет).
    std::string nextName() const;
    int    nextIndex() const noexcept { return nextIndex_.load(std::memory_order_relaxed); }
    /// Индекс СЕЙЧАС ИГРАЮЩЕГО трека в плейлисте (-1 — не задан).
    int    currentIndex() const noexcept { return curIndex_.load(std::memory_order_relaxed); }
    void   setCurrentIndex(int idx) noexcept { curIndex_.store(idx, std::memory_order_relaxed); }

    /// Сколько кадров текущего трека уже декодировано; дочитан ли текущий файл.
    int    decodedFrames() const noexcept { return decoded_.load(std::memory_order_relaxed); }
    bool   streamDone() const noexcept { return streamDone_.load(std::memory_order_relaxed); }

    /// Выдача блока в RT: дописать `frames` кадров каналов плеера.
    /// dst[c] — буфер канала c (c < channels()), куда ПЕРЕЗАПИСЫВАЮТСЯ значения.
    /// Возвращает true, если играет (недостающее — нули, позиция не двигается).
    /// RT-safe: без блокировок/аллокаций.
    bool render(int frames, float* const* dst, int channels) noexcept;

    /// Пики формы волны текущего трека (kPlayerWaveBins на канал), заполняются
    /// по мере декодирования. Копия под лёгким мьютексом.
    std::vector<std::vector<float>> waveform() const;
    int waveformBins() const noexcept { return kPlayerWaveBins; }
    /// Пики формы волны для произвольного файла (кэш на диске → иначе 0).
    /// true — в out заполнены peaks (channels × kPlayerWaveBins).
    bool peaksForPath(const std::string& path, std::vector<std::vector<float>>& out) const;

    // --- Микшер каналов файла (громкость/Mute/Solo) ---
    // Применяются в RT-рендере ПОСЛЕ чтения данных: gain — линейный множитель
    // (0 = выкл.), mute/solo — флаги. SoloTrack: если ни один канал не в соло —
    // все слышны; иначе слышны только solo-каналы. RT-safe (атомики).
    void setChannelGain(int ch, float lin) noexcept;
    void setChannelMute(int ch, bool on) noexcept;
    void setChannelSolo(int ch, bool on) noexcept;
    float channelGain(int ch) const noexcept;
    bool  channelMute(int ch) const noexcept;
    bool  channelSolo(int ch) const noexcept;
    void  setChannelMix(int ch, float lin, bool mute, bool solo) noexcept;
    /// Сбросить микшер каналов файла (все 0 дБ, mute/solo off).
    void  resetChannelMix() noexcept;
    /// Прогресс декодирования в памяти (вызывается загрузчиком).
    void  noteMemDecoded(int frames) noexcept { decoded_.store(frames, std::memory_order_relaxed); }

    // --- Состояние трека (индивидуально для каждого трека, в файле пиков .pk) ---
    // Патчинг каналов файла (канал файла → канал микшера): массив int32 по
    // каналам файла (strip id; -1 = не назначен, -2 = правый вход стерео-
    // канала / input_r), плюс микшер каналов файла: gain (линейный), mute, solo.
    /// Назначение канала файла k: stripId (>=0), -1 = не назначен, -2 = R (input_r).
    /// false — для этого трека патчинг не сохранён.
    bool trackPatchForPath(const std::string& path, std::vector<int>& out) const;
    /// Сохранить патчинг текущего трека (в файл пиков).
    void saveTrackPatch(const std::vector<int>& patch) const;
    /// Вернуть сохранённый патчинг текущего трека (если есть). true — out заполнен.
    bool trackPatch(std::vector<int>& out) const;
    /// Состояние микшера каналов трека (gain/mute/solo) из файла пиков.
    /// false — для этого трека не сохранено.
    struct TrackMixChannel { float gain = 1.0f; bool mute = false; bool solo = false; };
    bool trackMixForPath(const std::string& path, int channels, std::vector<TrackMixChannel>& out) const;
    /// Сохранить текущее состояние микшера каналов (gain/mute/solo) для трека
    /// path в файл пиков (рядом с патчингом).
    void saveTrackMixForPath(const std::string& path, int channels,
                             const std::vector<TrackMixChannel>& mix);
    /// Применить сохранённые для трека патчинг и микшер каналов к состоянию
    /// плеера (gain/mute/solo атомики; патчинг — через applyPatch-колбэк, зовёт
    /// API/Session). Возвращает true, если что-то из mix применилось.
    bool applyTrackStateForPath(const std::string& path);

    /// Частота движка (задаёт control/API перед рендером).
    void setEngineRate(int rate) noexcept { engineRate_.store(rate, std::memory_order_relaxed); }
    int  engineRate() const noexcept { return engineRate_.load(std::memory_order_relaxed); }

    /// Последняя ошибка декодера.
    std::string lastError() const;

    /// Обновить метаданные/пики текущего трека после бесшовного переключения
    /// (зовёт control-loop; RT сам этого не делает — там нельзя mutex).
    void syncMetaAfterSwitch();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    std::atomic<bool>     playing_{false};
    std::atomic<bool>     loop_{false};
    // Позиция в кадрах ФАЙЛА, фиксированная точка 32.32.
    static constexpr int kFracBits = 32;
    static constexpr double kFracOne = 4294967296.0;   // 2^32
    std::atomic<int64_t>  pos_{0};
    // Кадр файла, с которого начат текущий сегмент кольца (после seek/stop).
    // Полная позиция в файле = segBase_ + pos_>>32.
    std::atomic<int>      segBase_{0};
    std::atomic<int>      engineRate_{48000};
    std::atomic<int>      channels_{0};
    std::atomic<int>      frames_{0};
    std::atomic<int>      rate_{0};
    std::atomic<int>      decoded_{0};
    std::atomic<bool>     streamDone_{false};
    std::atomic<int>      nextIndex_{-1};
    std::atomic<int>      curIndex_{-1};
    std::atomic<bool>     quit_{false};
    std::atomic<void*>    memPl_{nullptr};   // MemPlaylist* (снапшот плейлиста)
    std::atomic<int>      memIdx_{-1};       // текущий трек в плейлисте
    // Микшер каналов файла (RT-чтение): gain лин., mute/solo.
    std::atomic<float>    chGain_[kPlayerMaxChannels];
    std::atomic<bool>     chMute_[kPlayerMaxChannels];
    std::atomic<bool>     chSolo_[kPlayerMaxChannels];

    void startDecoder();
    void stopDecoder();
    void decoderLoop();
    void startLoader();
    void stopLoader();
    void loaderLoop();
    bool renderMem(class MemPlaylist* mp, int frames, float* const* dst, int channels) noexcept;
    void syncMemMetaLocked();
    void rewindTo(int frame) noexcept;
    bool decodeTrack(const std::string& path, bool isNext, int startFrame = 0);
    // Кэш пиков на диске (~/.config/mixg/player/.peaks/<key>.pk):
    // загрузка/сохранение. Ключ — путь+size+mtime. false — нет кэша.
public:
    static bool loadPeaksCache(const std::string& path, int channels,
                               std::vector<std::vector<float>>& out);
    static void savePeaksCache(const std::string& path, int channels,
                               const std::vector<std::vector<float>>& peaks);
    /// Патчинг каналов в файле пиков (.pk, секция после peaks):
    /// int32 count + int32[count] (stripId / -1 / -2).
    static bool loadPatchCache(const std::string& path, int channels, std::vector<int>& out);
    static void savePatchCache(const std::string& path, int channels, const std::vector<int>& patch);
    /// Микшер каналов трека в файле пиков (.pk, v3): после секции патчинга —
    /// int32 count + count × [float gain, u8 mute, u8 solo] (с выравниванием).
    static bool loadMixCache(const std::string& path, int channels,
                             std::vector<TrackMixChannel>& out);
    static void saveMixCache(const std::string& path, int channels,
                             const std::vector<TrackMixChannel>& mix);
private:
    // Применить микшер каналов файла к готовому блоку (RT).
    void applyChannelMix(float* const* dst, int channels, int frames) noexcept;
    friend struct PlayerImplAccess;
};

} // namespace mixg
