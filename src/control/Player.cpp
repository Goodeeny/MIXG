// MIX.G — многоканальный файловый плеер с потоковым декодированием. См. Player.h.
//
// Модель кольца
// -------------
// Кольцо — float-буфер [kPlayerRingFrames × stride] (stride = kPlayerMaxChannels).
// Декодер пишет кадры последовательно в кольцо: сначала кадры текущего трека
// (сегмент 0), затем (если есть очередь) кадры следующего (сегмент 1).
// Позиции в кольце монотонно растут:
//   writePos — куда писать (writer = декодер);
//   readPos  — что уже прочитано (reader = RT).
// Свободно = kPlayerRingFrames − (writePos − readPos). Когда свободного нет,
// декодер ждёт (spaceCv).
//
// Сегменты: segStart[0] — начало текущего (кольцевой кадр), segStart[1] —
// начало следующего. При бесшовном переходе RT: метаданные «current» ← «next»,
// segStart[0] ← segStart[1], segStart[1] сбрасывается, pos ← 0.
//
// RT читает только атомики; ветки «метаданные для UI» (имя/пики) обновляет
// control-сторона (syncMetaAfterSwitch, вызывается из control-loop).
#include "control/Player.h"

#include <sndfile.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>

namespace mixg {

// ---- Режим «плейлист в памяти» ----
// Декодированный трек: data — interleaved float [frame*channels + ch],
// пики формы волны — kPlayerWaveBins на канал. После ready=true поля не
// меняются (RT читает их без блокировок).
struct MemTrack {
    std::string path;
    int channels = 0;
    int frames   = 0;
    int rate     = 48000;
    bool valid   = false;          // заголовок прочитан (файл читаемый)
    std::string error;
    std::vector<float> data;
    std::vector<std::vector<float>> peaks;   // под peaksMtx (RT не читает — только снимки)
    std::mutex peaksMtx;
    std::atomic<bool> ready{false};
    std::atomic<int>  decodedFrames{0};   // C: сколько кадров уже прочитано (играть можно сразу)
    std::atomic<bool> decoding{false};    // загрузчик сейчас читает этот трек
};

// Слот плейлиста: ссылка на (кэшированный) декодированный трек + свойства
// элемента списка (индекс/autoPlay — принадлежат снапшоту плейлиста).
struct MemSlot {
    std::shared_ptr<MemTrack> track;
    int  index = -1;
    bool autoPlay = false;
};

struct MemPlaylist {
    std::vector<MemSlot> slots;
    std::atomic<int> readyCount{0};
};

namespace {
// Снимок пиков трека под его мьютексом (пики меняются загрузчиком по мере чтения).
inline std::vector<std::vector<float>> snapPeaks(const MemTrack& t) {
    std::lock_guard<std::mutex> lk(const_cast<MemTrack&>(t).peaksMtx);
    return t.peaks;
}
} // namespace

namespace {

inline float lerp(float a, float b, float t) noexcept { return a + (b - a) * t; }

// Заголовок файла (без декодирования).
bool readTrackHeader(const std::string& path, int& ch, int& frames, int& rate, std::string& err) {
    SF_INFO info{};
    SNDFILE* sf = sf_open(path.c_str(), SFM_READ, &info);
    if (!sf) { err = std::string("не удалось открыть файл: ") + sf_strerror(nullptr); return false; }
    sf_close(sf);
    if (info.channels <= 0 || info.frames <= 0 || info.samplerate <= 0) { err = "файл пуст или не аудио"; return false; }
    if (info.channels > kPlayerMaxChannels) { err = "каналов в файле больше max"; return false; }
    ch = info.channels; frames = static_cast<int>(info.frames); rate = info.samplerate;
    return true;
}

struct SegMeta {
    std::string path;
    int channels = 0;
    int frames   = 0;
    int rate     = 48000;
};

// Публикация «следующего» сегмента (атомики — для RT без mutex).
struct SegPub {
    std::atomic<int64_t> start{-1};   // начало в кольце (-1 — нет сегмента)
    std::atomic<int>     channels{0};
    std::atomic<int>     frames{0};
    std::atomic<int>     rate{0};
    std::atomic<bool>    ready{false}; // полностью декодирован (можно переключать)
    std::atomic<int>     trackIndex{-1};
    std::mutex           pathMtx;
    std::string          path;
};

} // namespace

struct Player::Impl {
    // Кольцо.
    std::vector<float> ring;
    int stride = kPlayerMaxChannels;
    std::atomic<int64_t> writePos{0};
    std::atomic<int64_t> readPos{0};

    // Текущий сегмент (кольцевой кадр начала; RT хранит сам, но и для декодера).
    std::atomic<int64_t> curStart{0};
    SegPub next;

    // Метаданные для UI (control-сторона, под metaMtx).
    mutable std::mutex metaMtx;
    SegMeta curMeta;
    std::vector<std::vector<float>> curPeaks;

    // Очередь треков (control-сторона): первый элемент — следующий.
    std::mutex qMtx;
    std::vector<QueuedTrack> queue;

    // Декодер.
    std::thread dec;
    std::mutex decMtx;               // команды + spaceCv
    std::condition_variable cmdCv;   // есть новая команда / надо декодировать
    std::condition_variable spaceCv; // место в кольце освободилось
    std::string cmdPath;             // новый «текущий» трек
    int         cmdSeekFrame = 0;    // с какого кадра файла начать (seek/stop)
    bool        nextDeclared = false; // следующий сегмент уже поставлен / декодируется

    mutable std::mutex errMtx;
    std::string lastErr;

    // Поколение загрузки: растёт при новом load/unload. Декодер прерывает
    // текущее декодирование, если поколение изменилось (новый трек !).
    std::atomic<uint32_t> gen{0};

    // Флаг для control-loop: RT переключил сегмент → надо обновить meta/peaks.
    std::atomic<bool> switched{false};
    // Готовые пики следующего сегмента (для UI после переключения).
    std::mutex nextPeaksMtx;
    std::vector<std::vector<float>> nextPeaks;

    // ---- Режим «плейлист в памяти» (control-сторона) ----
    std::mutex memMtx;                       // memCache/retired/новый снапшот
    std::shared_ptr<MemPlaylist> memPlOwned; // текущий снапшот (control-сторона)
    std::unordered_map<std::string, std::shared_ptr<MemTrack>> memCache;
    std::vector<std::pair<std::chrono::steady_clock::time_point, std::shared_ptr<MemPlaylist>>> retired;
    std::thread loader;
    std::mutex loaderMtx;
    std::condition_variable loaderCv;
    bool loaderQuit = false;
};

Player::Player() : impl_(new Impl()) {
    Impl& I = *impl_;
    I.ring.assign(static_cast<size_t>(kPlayerRingFrames) * I.stride, 0.0f);
    for (int c = 0; c < kPlayerMaxChannels; ++c) {
        chGain_[c].store(1.0f, std::memory_order_relaxed);
        chMute_[c].store(false, std::memory_order_relaxed);
        chSolo_[c].store(false, std::memory_order_relaxed);
    }
}

Player::~Player() {
    quit_.store(true, std::memory_order_release);
    stopLoader();
    stopDecoder();
    // Снапшоты плейлиста во владении shared_ptr (memPlOwned/retired) —
    // просто снимаем публикацию, освободят сами.
    memPl_.store(nullptr, std::memory_order_release);
}

void Player::startDecoder() {
    if (impl_->dec.joinable()) return;
    quit_.store(false, std::memory_order_release);
    impl_->dec = std::thread([this] { decoderLoop(); });
}

void Player::stopDecoder() {
    if (!impl_) return;
    quit_.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(impl_->decMtx);
        impl_->cmdPath.clear();
    }
    impl_->cmdCv.notify_all();
    impl_->spaceCv.notify_all();
    if (impl_->dec.joinable()) impl_->dec.join();
}

// ---------------------------------------------------------------------------
// Транспорт
// ---------------------------------------------------------------------------
void Player::play() noexcept {
    if (channels() <= 0) return;
    playing_.store(true, std::memory_order_release);
}
void Player::pause() noexcept { playing_.store(false, std::memory_order_release); }
void Player::stop() noexcept {
    playing_.store(false, std::memory_order_release);
    if (inPlaylistMode()) { pos_.store(0, std::memory_order_release); return; }
    rewindTo(0);
}

void Player::seek(int frame) noexcept {
    if (frame < 0) frame = 0;
    const int total = frames_.load(std::memory_order_relaxed);
    if (total > 0 && frame > total) frame = total;
    if (inPlaylistMode()) {
        pos_.store(static_cast<int64_t>(frame) << kFracBits, std::memory_order_release);
        return;
    }
    rewindTo(frame);
}

// Перемотка с перезаписью кольца: декодер переоткрывает файл и декодирует
// с кадра `frame`, а RT играет от начала нового сегмента (pos=0, segBase=frame).
// Это нужно, т.к. в потоковом плеере данные, которые уже «прочитаны» и
// перезаписаны декодером в кольце, назад не вернуть.
void Player::rewindTo(int frame) noexcept {
    Impl& I = *impl_;
    if (channels() <= 0) return;
    I.gen.fetch_add(1, std::memory_order_acq_rel);
    segBase_.store(frame, std::memory_order_release);
    pos_.store(0, std::memory_order_release);
    // Кольцо сбрасываем: декодер начнёт писать с frame в те же места.
    I.writePos.store(0, std::memory_order_release);
    I.readPos.store(0, std::memory_order_release);
    I.curStart.store(0, std::memory_order_relaxed);
    I.next.start.store(-1, std::memory_order_release);
    I.next.ready.store(false, std::memory_order_release);
    I.next.channels.store(0, std::memory_order_relaxed);
    I.next.frames.store(0, std::memory_order_relaxed);
    I.next.rate.store(0, std::memory_order_relaxed);
    I.switched.store(false, std::memory_order_relaxed);
    streamDone_.store(false, std::memory_order_relaxed);
    decoded_.store(0, std::memory_order_relaxed);
    // Команда декодеру: переоткрыть ТОТ ЖЕ путь с кадра frame.
    {
        std::lock_guard<std::mutex> lk(I.decMtx);
        I.cmdPath = name();
        I.cmdSeekFrame = frame;
        I.nextDeclared = false;
    }
    I.cmdCv.notify_all();
    I.spaceCv.notify_all();
}
void Player::setLoop(bool on) noexcept { loop_.store(on, std::memory_order_relaxed); }

// ---------------------------------------------------------------------------
// Метаданные
// ---------------------------------------------------------------------------
std::string Player::name() const {
    std::lock_guard<std::mutex> lk(impl_->metaMtx);
    return impl_->curMeta.path;
}
std::string Player::nextName() const {
    std::lock_guard<std::mutex> lk(impl_->qMtx);
    return impl_->queue.empty() ? std::string() : impl_->queue.front().path;
}
std::string Player::lastError() const {
    std::lock_guard<std::mutex> lk(impl_->errMtx);
    return impl_->lastErr;
}
std::vector<std::vector<float>> Player::waveform() const {
    std::lock_guard<std::mutex> lk(impl_->metaMtx);
    return impl_->curPeaks;
}

void Player::setNextTrack(const std::string& path, int nextIndex) {
    std::vector<QueuedTrack> q;
    if (!path.empty()) q.push_back(QueuedTrack{path, nextIndex});
    setQueue(std::move(q));
}

void Player::clearNextTrack() {
    setQueue({});
}

void Player::setQueue(std::vector<QueuedTrack> tracks) {
    {
        std::lock_guard<std::mutex> lk(impl_->qMtx);
        impl_->queue = std::move(tracks);
    }
    nextIndex_.store(impl_->queue.empty() ? -1 : impl_->queue.front().index,
                     std::memory_order_relaxed);
    impl_->cmdCv.notify_all();
}

// ---------------------------------------------------------------------------
// A) Кэш пиков формы волны на диске (~/.config/mixg/player/.peaks/)
// ---------------------------------------------------------------------------
// Ключ — путь + размер + mtime: разные версии файла не путаются. Формат:
//   "MGPK"  u32 version | u32 bins | u32 channels | f32[channels*bins]
//   v1: только peaks;  v2: + патчинг (int32 cnt + cnt × stripId/-1/-2);
//   v3: + микшер каналов (int32 cnt + cnt × [f32 gain, u8 mute, u8 solo]).
// Загрузка/сохранение — control-поток/фоновый загрузчик (без RT-блокировок).
namespace {
std::string peaksCacheDir() {
    if (const char* e = std::getenv("MIXG_PEAKS_DIR")) {
        if (*e) return e;
    }
    const char* xdg = std::getenv("XDG_CONFIG_HOME");
    std::string base = (xdg && *xdg) ? std::string(xdg)
                                     : (std::string(std::getenv("HOME") ? std::getenv("HOME") : ".") + "/.config");
    return base + "/mixg/player/.peaks";
}
std::string peaksCacheFile(const std::string& path) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const auto sz = fs::file_size(path, ec);
    const auto mt = fs::last_write_time(path, ec);
    const long long mtc = ec ? 0 : static_cast<long long>(mt.time_since_epoch().count());
    // FNV-1a 64 от ключа (путь|размер|mtime).
    const std::string key = path + "|" + std::to_string(sz) + "|" + std::to_string(mtc);
    uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : key) { h ^= c; h *= 1099511628211ULL; }
    char name[40];
    std::snprintf(name, sizeof(name), "%016llx.pk", static_cast<unsigned long long>(h));
    return peaksCacheDir() + "/" + name;
}
} // namespace

bool Player::loadPeaksCache(const std::string& path, int channels,
                            std::vector<std::vector<float>>& out) {
    if (path.empty() || channels <= 0 || channels > kPlayerMaxChannels) return false;
    const std::string file = peaksCacheFile(path);
    std::ifstream in(file, std::ios::binary);
    if (!in) return false;
    char magic[4] = {};
    uint32_t ver = 0, bins = 0, ch = 0;
    in.read(magic, 4);
    in.read(reinterpret_cast<char*>(&ver), 4);
    in.read(reinterpret_cast<char*>(&bins), 4);
    in.read(reinterpret_cast<char*>(&ch), 4);
    if (!in || std::memcmp(magic, "MGPK", 4) != 0 || (ver != 1 && ver != 2 && ver != 3) ||
        static_cast<int>(bins) != kPlayerWaveBins || static_cast<int>(ch) != channels) return false;
    const size_t n = static_cast<size_t>(bins) * static_cast<size_t>(ch);
    std::vector<float> flat(n, 0.0f);
    in.read(reinterpret_cast<char*>(flat.data()), static_cast<std::streamsize>(n * sizeof(float)));
    if (!in) return false;
    out.assign(static_cast<size_t>(ch), std::vector<float>(bins, 0.0f));
    bool any = false;
    for (uint32_t c = 0; c < ch; ++c) {
        for (uint32_t b = 0; b < bins; ++b) {
            const float v = flat[static_cast<size_t>(c) * bins + b];
            out[c][b] = v;
            if (v != 0.0f) any = true;
        }
    }
    // Файл мог быть создан только ради патчинга (savePatchCache для ещё не
    // посчитанного трека) — пики нулевые. Такой кэш невалиден: волну надо
    // пересчитать по файлу (иначе она так и останется пустой).
    if (!any) return false;
    return true;
}

namespace {
// Сериализация секции микшера каналов (v3): int32 count + count × [f32 gain, u8 mute, u8 solo].
void writeMixSection(std::ostream& out, const std::vector<Player::TrackMixChannel>& mix) {
    const int32_t n = static_cast<int32_t>(std::min<size_t>(mix.size(), static_cast<size_t>(kPlayerMaxChannels)));
    out.write(reinterpret_cast<const char*>(&n), 4);
    for (int32_t i = 0; i < n; ++i) {
        const float g = mix[static_cast<size_t>(i)].gain;
        const uint8_t m = mix[static_cast<size_t>(i)].mute ? 1 : 0;
        const uint8_t s = mix[static_cast<size_t>(i)].solo ? 1 : 0;
        out.write(reinterpret_cast<const char*>(&g), 4);
        out.write(reinterpret_cast<const char*>(&m), 1);
        out.write(reinterpret_cast<const char*>(&s), 1);
    }
}
} // namespace

// Внутренний помощник: читает секции патчинга и микшера из .pk до перезаписи.
namespace {
void readTailSections(const std::string& file, int channels, std::vector<int>& patch,
                      std::vector<Player::TrackMixChannel>& mix) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return;
    char magic[4] = {}; uint32_t ver = 0, bins = 0, ch = 0;
    in.read(magic, 4);
    in.read(reinterpret_cast<char*>(&ver), 4);
    in.read(reinterpret_cast<char*>(&bins), 4);
    in.read(reinterpret_cast<char*>(&ch), 4);
    if (!in || std::memcmp(magic, "MGPK", 4) != 0 || (ver != 2 && ver != 3) ||
        static_cast<int>(bins) != kPlayerWaveBins || static_cast<int>(ch) != channels) return;
    in.seekg(static_cast<std::streamoff>(16 + static_cast<size_t>(bins) * ch * sizeof(float)));
    int32_t cnt = 0;
    in.read(reinterpret_cast<char*>(&cnt), 4);
    if (in && cnt > 0 && cnt <= kPlayerMaxChannels) {
        patch.resize(static_cast<size_t>(cnt));
        in.read(reinterpret_cast<char*>(patch.data()), static_cast<std::streamsize>(cnt * sizeof(int32_t)));
        if (!in) patch.clear();
    }
    if (ver != 3 || !in) return;
    int32_t mcnt = 0;
    in.read(reinterpret_cast<char*>(&mcnt), 4);
    if (!in || mcnt <= 0 || mcnt > kPlayerMaxChannels) return;
    mix.assign(static_cast<size_t>(mcnt), Player::TrackMixChannel{});
    for (int32_t i = 0; i < mcnt; ++i) {
        float g = 1.0f; uint8_t m = 0, s = 0;
        in.read(reinterpret_cast<char*>(&g), 4);
        in.read(reinterpret_cast<char*>(&m), 1);
        in.read(reinterpret_cast<char*>(&s), 1);
        if (!in) { mix.clear(); return; }
        mix[static_cast<size_t>(i)].gain = g;
        mix[static_cast<size_t>(i)].mute = m != 0;
        mix[static_cast<size_t>(i)].solo = s != 0;
    }
}
// Общий писатель .pk v3: peaks + патчинг + микшер.
void writePkFile(const std::string& file, int channels,
                 const std::vector<std::vector<float>>& peaks,
                 const std::vector<int>& patch,
                 const std::vector<Player::TrackMixChannel>& mix) {
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (!out) return;
    const uint32_t ver = 3, bins = static_cast<uint32_t>(kPlayerWaveBins), ch = static_cast<uint32_t>(channels);
    out.write("MGPK", 4);
    out.write(reinterpret_cast<const char*>(&ver), 4);
    out.write(reinterpret_cast<const char*>(&bins), 4);
    out.write(reinterpret_cast<const char*>(&ch), 4);
    std::vector<float> flat(static_cast<size_t>(bins) * static_cast<size_t>(ch), 0.0f);
    for (uint32_t c = 0; c < ch; ++c)
        for (uint32_t b = 0; b < bins; ++b)
            flat[static_cast<size_t>(c) * bins + b] =
                b < peaks[c].size() ? peaks[c][b] : 0.0f;
    out.write(reinterpret_cast<const char*>(flat.data()), static_cast<std::streamsize>(flat.size() * sizeof(float)));
    const int32_t pcnt = static_cast<int32_t>(std::min<size_t>(patch.size(), kPlayerMaxChannels));
    out.write(reinterpret_cast<const char*>(&pcnt), 4);
    if (pcnt > 0) {
        std::vector<int32_t> p32(static_cast<size_t>(pcnt), -1);
        for (size_t i = 0; i < static_cast<size_t>(pcnt); ++i) p32[i] = patch[i];
        out.write(reinterpret_cast<const char*>(p32.data()), static_cast<std::streamsize>(p32.size() * sizeof(int32_t)));
    }
    writeMixSection(out, mix);
}
} // namespace

void Player::savePeaksCache(const std::string& path, int channels,
                            const std::vector<std::vector<float>>& peaks) {
    if (path.empty() || channels <= 0 || channels > kPlayerMaxChannels) return;
    if (static_cast<int>(peaks.size()) < channels) return;
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories(peaksCacheDir(), ec);
    const std::string file = peaksCacheFile(path);
    // Сохраняем существующие патчинг и микшер (если есть) — перезапись пиков
    // их не теряет. ВАЖНО: читаем ДО открытия файла на запись.
    std::vector<int> patch;
    std::vector<TrackMixChannel> mix;
    readTailSections(file, channels, patch, mix);
    writePkFile(file, channels, peaks, patch, mix);
}

bool Player::loadPatchCache(const std::string& path, int channels, std::vector<int>& out) {
    if (path.empty() || channels <= 0 || channels > kPlayerMaxChannels) return false;
    std::ifstream in(peaksCacheFile(path), std::ios::binary);
    if (!in) return false;
    char magic[4] = {}; uint32_t ver = 0, bins = 0, ch = 0;
    in.read(magic, 4);
    in.read(reinterpret_cast<char*>(&ver), 4);
    in.read(reinterpret_cast<char*>(&bins), 4);
    in.read(reinterpret_cast<char*>(&ch), 4);
    if (!in || std::memcmp(magic, "MGPK", 4) != 0 || (ver != 2 && ver != 3) ||
        static_cast<int>(bins) != kPlayerWaveBins || static_cast<int>(ch) != channels) return false;
    in.seekg(static_cast<std::streamoff>(16 + static_cast<size_t>(bins) * ch * sizeof(float)));
    int32_t cnt = 0;
    in.read(reinterpret_cast<char*>(&cnt), 4);
    if (!in || cnt <= 0 || cnt > kPlayerMaxChannels) return false;
    std::vector<int32_t> p32(static_cast<size_t>(cnt));
    in.read(reinterpret_cast<char*>(p32.data()), static_cast<std::streamsize>(cnt * sizeof(int32_t)));
    if (!in) return false;
    out.assign(p32.begin(), p32.end());
    return true;
}

bool Player::loadMixCache(const std::string& path, int channels, std::vector<TrackMixChannel>& out) {
    if (path.empty() || channels <= 0 || channels > kPlayerMaxChannels) return false;
    std::ifstream in(peaksCacheFile(path), std::ios::binary);
    if (!in) return false;
    char magic[4] = {}; uint32_t ver = 0, bins = 0, ch = 0;
    in.read(magic, 4);
    in.read(reinterpret_cast<char*>(&ver), 4);
    in.read(reinterpret_cast<char*>(&bins), 4);
    in.read(reinterpret_cast<char*>(&ch), 4);
    if (!in || std::memcmp(magic, "MGPK", 4) != 0 || ver != 3 ||
        static_cast<int>(bins) != kPlayerWaveBins || static_cast<int>(ch) != channels) return false;
    // Пропускаем peaks, затем секцию патчинга, затем читаем mix.
    const std::streamoff peaksEnd = static_cast<std::streamoff>(16 + static_cast<size_t>(bins) * ch * sizeof(float));
    in.seekg(peaksEnd);
    int32_t pcnt = 0;
    in.read(reinterpret_cast<char*>(&pcnt), 4);
    if (!in || pcnt < 0 || pcnt > kPlayerMaxChannels) return false;
    in.seekg(static_cast<std::streamoff>(pcnt) * sizeof(int32_t), std::ios::cur);
    int32_t mcnt = 0;
    in.read(reinterpret_cast<char*>(&mcnt), 4);
    if (!in || mcnt <= 0 || mcnt > kPlayerMaxChannels) return false;
    out.assign(static_cast<size_t>(mcnt), TrackMixChannel{});
    for (int32_t i = 0; i < mcnt; ++i) {
        float g = 1.0f; uint8_t m = 0, s = 0;
        in.read(reinterpret_cast<char*>(&g), 4);
        in.read(reinterpret_cast<char*>(&m), 1);
        in.read(reinterpret_cast<char*>(&s), 1);
        if (!in || !(g >= 0.0f)) return false;
        out[static_cast<size_t>(i)].gain = g;
        out[static_cast<size_t>(i)].mute = m != 0;
        out[static_cast<size_t>(i)].solo = s != 0;
    }
    return true;
}

void Player::saveMixCache(const std::string& path, int channels, const std::vector<TrackMixChannel>& mix) {
    if (path.empty() || channels <= 0 || channels > kPlayerMaxChannels) return;
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories(peaksCacheDir(), ec);
    // Перезапись файла с сохранением пиков и патчинга (v3).
    std::vector<std::vector<float>> peaks;
    if (!loadPeaksCache(path, channels, peaks))
        peaks.assign(static_cast<size_t>(channels), std::vector<float>(kPlayerWaveBins, 0.0f));
    std::vector<int> patch;
    loadPatchCache(path, channels, patch);
    const std::string file = peaksCacheFile(path);
    writePkFile(file, channels, peaks, patch, mix);
}

void Player::savePatchCache(const std::string& path, int channels, const std::vector<int>& patch) {
    if (path.empty() || channels <= 0 || channels > kPlayerMaxChannels) return;
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories(peaksCacheDir(), ec);
    // Перезапись файла целиком с сохранением пиков (v3) и существующего mix.
    std::vector<std::vector<float>> peaks;
    if (!loadPeaksCache(path, channels, peaks)) {
        // Нет пиков — создаём пустые, патчинг всё равно сохранится.
        peaks.assign(static_cast<size_t>(channels), std::vector<float>(kPlayerWaveBins, 0.0f));
    }
    std::vector<TrackMixChannel> mix;
    loadMixCache(path, channels, mix);
    const std::string file = peaksCacheFile(path);
    writePkFile(file, channels, peaks, patch, mix);
}

bool Player::trackPatchForPath(const std::string& path, std::vector<int>& out) const {
    SF_INFO info{};
    SNDFILE* sf = sf_open(path.c_str(), SFM_READ, &info);
    if (!sf) return false;
    const int ch = std::min(info.channels, kPlayerMaxChannels);
    sf_close(sf);
    return loadPatchCache(path, ch, out);
}

bool Player::trackPatch(std::vector<int>& out) const {
    std::string path;
    {
        std::lock_guard<std::mutex> lk(impl_->metaMtx);
        path = impl_->curMeta.path;
    }
    if (path.empty()) return false;
    return trackPatchForPath(path, out);
}

void Player::saveTrackPatch(const std::vector<int>& patch) const {
    int ch = channels();
    std::string path;
    {
        std::lock_guard<std::mutex> lk(impl_->metaMtx);
        path = impl_->curMeta.path;
        ch = impl_->curMeta.channels;
    }
    if (path.empty() || ch <= 0) return;
    savePatchCache(path, ch, patch);
}

bool Player::trackMixForPath(const std::string& path, int channels,
                             std::vector<TrackMixChannel>& out) const {
    return loadMixCache(path, channels, out);
}

void Player::saveTrackMixForPath(const std::string& path, int channels,
                                 const std::vector<TrackMixChannel>& mix) {
    saveMixCache(path, channels, mix);
}

// Применить сохранённые для трека патчинг и микшер каналов к состоянию плеера.
// Патчинг (strip → input) применяет вызывающий (API/Session), т.к. это модель
// микшера; здесь — микшер каналов файла (gain/mute/solo — атомики плеера).
bool Player::applyTrackStateForPath(const std::string& path) {
    int ch = 0;
    {
        SF_INFO info{};
        SNDFILE* sf = sf_open(path.c_str(), SFM_READ, &info);
        if (!sf) return false;
        ch = std::min(info.channels, kPlayerMaxChannels);
        sf_close(sf);
    }
    if (ch <= 0) return false;
    std::vector<TrackMixChannel> mix;
    const bool haveMix = loadMixCache(path, ch, mix);
    if (haveMix) {
        for (int c = 0; c < kPlayerMaxChannels; ++c) {
            if (c < static_cast<int>(mix.size())) {
                const TrackMixChannel& m = mix[static_cast<size_t>(c)];
                setChannelMix(c, std::clamp(m.gain, 0.0f, 4.0f), m.mute, m.solo);
            } else {
                setChannelMix(c, 1.0f, false, false);
            }
        }
    } else {
        resetChannelMix();
    }
    return haveMix;
}

bool Player::peaksForPath(const std::string& path, std::vector<std::vector<float>>& out) const {
    // Текущий трек: пики из памяти (могут быть частично заполнены).
    {
        std::lock_guard<std::mutex> lk(impl_->metaMtx);
        if (!impl_->curPeaks.empty() && !path.empty() && impl_->curMeta.path == path) {
            out = impl_->curPeaks;
            return true;
        }
    }
    // Иначе — только кэш на диске (без декодирования).
    SF_INFO info{};
    SNDFILE* sf = sf_open(path.c_str(), SFM_READ, &info);
    if (!sf) return false;
    const int ch = std::min(info.channels, kPlayerMaxChannels);
    sf_close(sf);
    return loadPeaksCache(path, ch, out);
}

// ---------------------------------------------------------------------------
// Микшер каналов файла (громкость/Mute/Solo)
// ---------------------------------------------------------------------------
void Player::setChannelGain(int ch, float lin) noexcept {
    if (ch < 0 || ch >= kPlayerMaxChannels) return;
    if (!(lin >= 0.0f)) lin = 0.0f;
    chGain_[ch].store(lin, std::memory_order_relaxed);
}
void Player::setChannelMute(int ch, bool on) noexcept {
    if (ch < 0 || ch >= kPlayerMaxChannels) return;
    chMute_[ch].store(on, std::memory_order_relaxed);
}
void Player::setChannelSolo(int ch, bool on) noexcept {
    if (ch < 0 || ch >= kPlayerMaxChannels) return;
    chSolo_[ch].store(on, std::memory_order_relaxed);
}
float Player::channelGain(int ch) const noexcept {
    return (ch < 0 || ch >= kPlayerMaxChannels) ? 0.0f : chGain_[ch].load(std::memory_order_relaxed);
}
bool Player::channelMute(int ch) const noexcept {
    return (ch < 0 || ch >= kPlayerMaxChannels) ? false : chMute_[ch].load(std::memory_order_relaxed);
}
bool Player::channelSolo(int ch) const noexcept {
    return (ch < 0 || ch >= kPlayerMaxChannels) ? false : chSolo_[ch].load(std::memory_order_relaxed);
}
void Player::setChannelMix(int ch, float lin, bool mute, bool solo) noexcept {
    setChannelGain(ch, lin);
    setChannelMute(ch, mute);
    setChannelSolo(ch, solo);
}
void Player::resetChannelMix() noexcept {
    for (int c = 0; c < kPlayerMaxChannels; ++c) setChannelMix(c, 1.0f, false, false);
}

// Применить микшер к выходу канала (RT-safe, без блокировок).
void Player::applyChannelMix(float* const* dst, int channels, int frames) noexcept {
    if (!dst || channels <= 0 || frames <= 0) return;
    const int n = std::min(channels, kPlayerMaxChannels);
    bool anySolo = false;
    for (int c = 0; c < n; ++c) {
        if (chSolo_[c].load(std::memory_order_relaxed)) { anySolo = true; break; }
    }
    for (int c = 0; c < n; ++c) {
        float* d = dst[c];
        if (!d) continue;
        const bool solo = chSolo_[c].load(std::memory_order_relaxed);
        const bool mute = chMute_[c].load(std::memory_order_relaxed);
        const float g = chGain_[c].load(std::memory_order_relaxed);
        const float k = (mute || (anySolo && !solo)) ? 0.0f : g;
        if (k == 1.0f) continue;
        if (k == 0.0f) { for (int i = 0; i < frames; ++i) d[i] = 0.0f; continue; }
        for (int i = 0; i < frames; ++i) d[i] *= k;
    }
}

// ---------------------------------------------------------------------------
// load / loadAndPlay / unload
// ---------------------------------------------------------------------------
bool Player::load(const std::string& path, std::string& err) {
    SF_INFO info{};
    SNDFILE* sf = sf_open(path.c_str(), SFM_READ, &info);
    if (!sf) {
        err = std::string("не удалось открыть файл: ") + sf_strerror(nullptr);
        return false;
    }
    if (info.channels <= 0 || info.frames <= 0 || info.samplerate <= 0) {
        sf_close(sf);
        err = "файл пуст или не аудио";
        return false;
    }
    if (info.channels > kPlayerMaxChannels) {
        sf_close(sf);
        err = "каналов в файле больше " + std::to_string(kPlayerMaxChannels);
        return false;
    }
    sf_close(sf);

    // Обычная загрузка одного файла (кольцевой режим) — выйти из плейлиста.
    unloadPlaylistInMemory();

    Impl& I = *impl_;
    playing_.store(false, std::memory_order_release);
    pos_.store(0, std::memory_order_release);
    segBase_.store(0, std::memory_order_relaxed);
    decoded_.store(0, std::memory_order_relaxed);
    streamDone_.store(false, std::memory_order_relaxed);
    I.writePos.store(0, std::memory_order_release);
    I.readPos.store(0, std::memory_order_release);
    I.curStart.store(0, std::memory_order_relaxed);
    I.next.start.store(-1, std::memory_order_release);
    I.next.ready.store(false, std::memory_order_release);
    I.next.channels.store(0, std::memory_order_relaxed);
    I.next.frames.store(0, std::memory_order_relaxed);
    I.next.rate.store(0, std::memory_order_relaxed);
    I.next.trackIndex.store(-1, std::memory_order_relaxed);
    I.switched.store(false, std::memory_order_relaxed);
    curIndex_.store(-1, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lk(I.metaMtx);
        I.curMeta.path = path;
        I.curMeta.channels = info.channels;
        I.curMeta.frames = static_cast<int>(info.frames);
        I.curMeta.rate = info.samplerate;
        I.curPeaks.assign(static_cast<size_t>(info.channels),
                          std::vector<float>(kPlayerWaveBins, 0.0f));
    }
    {
        std::lock_guard<std::mutex> lk(I.nextPeaksMtx);
        I.nextPeaks.clear();
    }
    channels_.store(info.channels, std::memory_order_relaxed);
    frames_.store(static_cast<int>(info.frames), std::memory_order_relaxed);
    rate_.store(info.samplerate, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lk(I.errMtx);
        I.lastErr.clear();
    }
    I.gen.fetch_add(1, std::memory_order_acq_rel);
    {
        std::lock_guard<std::mutex> lk(I.decMtx);
        I.cmdPath = path;
        I.cmdSeekFrame = 0;
        I.nextDeclared = false;
    }
    startDecoder();
    I.cmdCv.notify_all();
    I.spaceCv.notify_all();
    return true;
}

bool Player::loadAndPlay(const std::string& path, std::string& err) {
    if (!load(path, err)) return false;
    playing_.store(true, std::memory_order_release);
    return true;
}

void Player::unload() {
    unloadPlaylistInMemory();
    stopDecoder();
    Impl& I = *impl_;
    I.gen.fetch_add(1, std::memory_order_acq_rel);
    playing_.store(false, std::memory_order_release);
    pos_.store(0, std::memory_order_release);
    I.writePos.store(0, std::memory_order_relaxed);
    I.readPos.store(0, std::memory_order_relaxed);
    I.curStart.store(0, std::memory_order_relaxed);
    I.next.start.store(-1, std::memory_order_release);
    I.next.ready.store(false, std::memory_order_release);
    I.next.channels.store(0, std::memory_order_relaxed);
    I.next.frames.store(0, std::memory_order_relaxed);
    I.next.rate.store(0, std::memory_order_relaxed);
    I.next.trackIndex.store(-1, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lk(I.qMtx);
        I.queue.clear();
    }
    nextIndex_.store(-1, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lk(I.metaMtx);
        I.curMeta = SegMeta{};
        I.curPeaks.clear();
    }
    {
        std::lock_guard<std::mutex> lk(I.nextPeaksMtx);
        I.nextPeaks.clear();
    }
    channels_.store(0, std::memory_order_relaxed);
    frames_.store(0, std::memory_order_relaxed);
    rate_.store(0, std::memory_order_relaxed);
    decoded_.store(0, std::memory_order_relaxed);
    streamDone_.store(false, std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------
// Декодер-поток
// ---------------------------------------------------------------------------
void Player::decoderLoop() {
    using namespace std::chrono_literals;
    Impl& I = *impl_;

    std::string curPath;
    int curSeek = 0;
    for (;;) {
        if (quit_.load(std::memory_order_acquire)) return;

        // 1) Ждём команду (новый текущий трек) ИЛИ необходимость декодировать
        //    следующий (очередь не пуста, а сегмент next ещё не объявлен).
        auto needNext = [&]() {
            if (I.nextDeclared) return false;
            std::lock_guard<std::mutex> lk(I.qMtx);
            return !I.queue.empty();
        };
        {
            std::unique_lock<std::mutex> lk(I.decMtx);
            I.cmdCv.wait_for(lk, 20ms, [&] {
                if (quit_.load()) return true;
                if (!I.cmdPath.empty()) return true;
                return needNext();
            });
            if (quit_.load(std::memory_order_acquire)) return;
            if (!I.cmdPath.empty()) {
                curPath = I.cmdPath;
                curSeek = I.cmdSeekFrame;
                I.cmdPath.clear();
                I.nextDeclared = false;
            }
        }
        if (!curPath.empty()) {
            // 2) Декодируем текущий трек в кольцо (блоками, пока не дочитаем).
            if (!decodeTrack(curPath, /*isNext=*/false, curSeek)) {
                streamDone_.store(true, std::memory_order_relaxed);
                curPath.clear();
                continue;
            }
            curPath.clear();
        }

        // 3) Если текущий уже дочитан (streamDone) и в очереди есть следующий,
        //    декодируем его в то же кольцо (сегмент 1).
        if (streamDone_.load(std::memory_order_relaxed) && needNext()) {
            std::string np;
            int nidx = -1;
            {
                std::lock_guard<std::mutex> lk(I.qMtx);
                if (!I.queue.empty()) { np = I.queue.front().path; nidx = I.queue.front().index; }
            }
            if (!np.empty()) {
                const int64_t nstart = I.writePos.load(std::memory_order_relaxed);
                I.next.start.store(nstart, std::memory_order_release);
                I.next.trackIndex.store(nidx, std::memory_order_relaxed);
                I.next.ready.store(false, std::memory_order_release);
                I.nextDeclared = true;
                if (!decodeTrack(np, /*isNext=*/true)) {
                    I.next.start.store(-1, std::memory_order_release);
                    I.next.ready.store(false, std::memory_order_release);
                    I.nextDeclared = false;
                }
            }
        }
    }
}

// Декодировать файл в кольцо. isNext=false — текущий трек; isNext=true — сегмент
// 1 (следующий): пишем в то же кольцо, но выставляем I.next.* и ready в конце.
// startFrame > 0 — перемотка: декодируем с этого кадра файла (кольцо уже
// сброшено вызывающей rewindTo).
bool Player::decodeTrack(const std::string& path, bool isNext, int startFrame) {
    using namespace std::chrono_literals;
    Impl& I = *impl_;
    const int ringFrames = kPlayerRingFrames;
    const int stride = I.stride;

    SF_INFO info{};
    SNDFILE* sf = sf_open(path.c_str(), SFM_READ, &info);
    if (!sf) {
        std::lock_guard<std::mutex> lk(I.errMtx);
        I.lastErr = std::string("не удалось открыть файл: ") + sf_strerror(nullptr);
        return false;
    }
    int ch = info.channels;
    if (ch <= 0 || info.frames <= 0 || info.samplerate <= 0) {
        sf_close(sf);
        std::lock_guard<std::mutex> lk(I.errMtx);
        I.lastErr = "файл пуст или не аудио";
        return false;
    }
    if (ch > kPlayerMaxChannels) ch = kPlayerMaxChannels;
    const sf_count_t totalFrames = info.frames;
    sf_count_t startF = (startFrame > 0) ? static_cast<sf_count_t>(startFrame) : 0;
    if (startF > totalFrames) startF = totalFrames;
    if (startF > 0) sf_seek(sf, startF, SEEK_SET);

    // Пики: для текущего — в I.curPeaks (под metaMtx); для следующего —
    // в локальный вектор, затем в I.nextPeaks (под nextPeaksMtx).
    std::vector<std::vector<float>> peaks(static_cast<size_t>(ch),
                                          std::vector<float>(kPlayerWaveBins, 0.0f));

    constexpr int kBlock = 4096;
    std::vector<float> tmp(static_cast<size_t>(kBlock) * static_cast<size_t>(ch));
    sf_count_t filePos = startF;
    int64_t wpos = I.writePos.load(std::memory_order_relaxed);

    const uint32_t myGen = I.gen.load(std::memory_order_acquire);
    while (filePos < totalFrames) {
        if (quit_.load(std::memory_order_acquire)) { sf_close(sf); return false; }
        // Новый load/unload — прервать декодирование этого файла.
        if (I.gen.load(std::memory_order_acquire) != myGen) { sf_close(sf); return false; }

        const int64_t rd = I.readPos.load(std::memory_order_acquire);
        const int64_t wr = I.writePos.load(std::memory_order_relaxed);
        int64_t freeFrames = ringFrames - (wr - rd);
        if (freeFrames <= 0) {
            std::unique_lock<std::mutex> lk(I.decMtx);
            I.spaceCv.wait_for(lk, 20ms, [&] {
                return quit_.load() ||
                       I.gen.load(std::memory_order_acquire) != myGen ||
                       (I.writePos.load(std::memory_order_relaxed) -
                        I.readPos.load(std::memory_order_acquire)) < ringFrames;
            });
            continue;
        }
        const int want = static_cast<int>(std::min<sf_count_t>(
            std::min<sf_count_t>(totalFrames - filePos, kBlock), freeFrames));

        const sf_count_t got = sf_readf_float(sf, tmp.data(), want);
        if (got <= 0) break;

        for (int f = 0; f < static_cast<int>(got); ++f) {
            const int64_t ringIdx = (wpos + f) % ringFrames;
            float* dst = &I.ring[static_cast<size_t>(ringIdx) * stride];
            const float* src = &tmp[static_cast<size_t>(f) * ch];
            for (int c = 0; c < ch; ++c) dst[c] = src[c];
            for (int c = ch; c < stride; ++c) dst[c] = 0.0f;
        }
        // Пики (по бинам, на лету).
        for (int f = 0; f < static_cast<int>(got); ++f) {
            const sf_count_t gf = filePos + f;
            int bin = static_cast<int>((gf * kPlayerWaveBins) / totalFrames);
            if (bin < 0) bin = 0;
            if (bin >= kPlayerWaveBins) bin = kPlayerWaveBins - 1;
            for (int c = 0; c < ch; ++c) {
                const float v = std::fabs(tmp[static_cast<size_t>(f) * ch + c]);
                float& m = peaks[static_cast<size_t>(c)][static_cast<size_t>(bin)];
                if (v > m) m = v > 1.0f ? 1.0f : v;
            }
        }
        filePos += got;
        wpos += got;
        I.writePos.store(wpos, std::memory_order_release);
        if (!isNext) {
            decoded_.store(static_cast<int>(std::min<sf_count_t>(filePos - startF, totalFrames)),
                           std::memory_order_relaxed);
            // Отдаём пики в UI постепенно (под metaMtx, control-поток).
            std::lock_guard<std::mutex> lk(I.metaMtx);
            I.curPeaks = peaks;
        }
    }
    sf_close(sf);

    // A) Сохранить пики текущего трека в кэш (целиком, по дочитанному файлу).
    if (!isNext) {
        // Текущий файл дочитан до конца — пики полные (startFrame=0) → кэш.
        if (startFrame <= 0 && filePos >= totalFrames)
            savePeaksCache(path, ch, peaks);
    }

    if (isNext) {
        {
            std::lock_guard<std::mutex> lk(I.nextPeaksMtx);
            I.nextPeaks = peaks;
        }
        I.next.channels.store(ch, std::memory_order_release);
        I.next.frames.store(static_cast<int>(totalFrames), std::memory_order_release);
        I.next.rate.store(info.samplerate, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lk(I.next.pathMtx);
            I.next.path = path;
        }
        I.next.ready.store(true, std::memory_order_release);
    } else {
        streamDone_.store(true, std::memory_order_relaxed);
    }
    return true;
}

// ---------------------------------------------------------------------------
// RT: чтение из кольца
// ---------------------------------------------------------------------------
bool Player::render(int frames, float* const* dst, int channels) noexcept {
    if (!playing_.load(std::memory_order_acquire)) return false;
    if (MemPlaylist* mp = static_cast<MemPlaylist*>(memPl_.load(std::memory_order_acquire)))
        return renderMem(mp, frames, dst, channels);
    int ch = channels_.load(std::memory_order_relaxed);
    int nFile = frames_.load(std::memory_order_relaxed);
    if (ch <= 0 || channels <= 0) return false;

    Impl& I = *impl_;
    const int ringFrames = kPlayerRingFrames;
    const int stride = I.stride;

    // Кадр файла, с которого начат сегмент (после seek/stop): длина сегмента
    // для проверки конца трека = nFile − segBase.
    int segBase = segBase_.load(std::memory_order_relaxed);
    int nSeg = nFile - segBase;
    if (nSeg <= 0) nSeg = 0;

    int64_t q = pos_.load(std::memory_order_relaxed);
    const int er = engineRate_.load(std::memory_order_relaxed);
    int fr = rate_.load(std::memory_order_relaxed);
    const bool loop = loop_.load(std::memory_order_relaxed);

    int64_t curStart = I.curStart.load(std::memory_order_relaxed);
    int64_t rd = I.readPos.load(std::memory_order_relaxed);

    const int64_t wr = I.writePos.load(std::memory_order_acquire);

    for (int i = 0; i < frames; ++i) {
        // Конец текущего трека (в пределах сегмента)?
        if (nSeg > 0 && (q >> kFracBits) >= nSeg) {
            // Есть готовый следующий сегмент — переключаемся бесшовно.
            if (I.next.ready.load(std::memory_order_acquire) &&
                I.next.start.load(std::memory_order_acquire) >= 0) {
                curStart = I.next.start.load(std::memory_order_acquire);
                const int nch = I.next.channels.load(std::memory_order_acquire);
                const int nf  = I.next.frames.load(std::memory_order_acquire);
                const int nr  = I.next.rate.load(std::memory_order_acquire);
                const int nidx = I.next.trackIndex.load(std::memory_order_acquire);
                if (nidx >= 0) curIndex_.store(nidx, std::memory_order_relaxed);
                channels_.store(nch, std::memory_order_relaxed);
                frames_.store(nf, std::memory_order_relaxed);
                rate_.store(nr, std::memory_order_relaxed);
                ch = nch; nFile = nf; fr = nr;
                segBase = 0; segBase_.store(0, std::memory_order_relaxed);
                nSeg = nf;
                I.next.ready.store(false, std::memory_order_release);
                I.next.start.store(-1, std::memory_order_release);
                I.next.channels.store(0, std::memory_order_relaxed);
                I.next.frames.store(0, std::memory_order_relaxed);
                I.next.rate.store(0, std::memory_order_relaxed);
                q = 0;
                decoded_.store(nf, std::memory_order_relaxed);
                I.switched.store(true, std::memory_order_release);
                // continue в цикле с новым треком
            } else if (loop) {
                q -= static_cast<int64_t>(nSeg) << kFracBits;
                if (q < 0) q = 0;
                rd = curStart;   // перечитываем сегмент с начала
            } else {
                // Конец последнего трека.
                for (int c = 0; c < channels; ++c) {
                    float* d = dst[c];
                    if (d) for (int j = i; j < frames; ++j) d[j] = 0.0f;
                }
                pos_.store(static_cast<int64_t>(nSeg) << kFracBits, std::memory_order_release);
                playing_.store(false, std::memory_order_release);
                I.readPos.store(rd, std::memory_order_release);
                I.curStart.store(curStart, std::memory_order_relaxed);
                return true;
            }
        }

        const int64_t idx = q >> kFracBits;
        const int64_t ring0 = curStart + idx;
        const int64_t ring1 = curStart + idx + 1;

        // Данные ещё не декодированы — тишина, позицию не двигаем.
        if (!(ring0 >= rd && ring0 + 1 <= wr)) {
            for (int c = 0; c < channels; ++c) if (dst[c]) dst[c][i] = 0.0f;
            continue;
        }

        const int r0 = static_cast<int>(ring0 % ringFrames);
        const int r1 = static_cast<int>(ring1 % ringFrames);
        const float t = static_cast<float>(
            static_cast<double>(q & ((int64_t{1} << kFracBits) - 1)) / kFracOne);
        const float* a = &I.ring[static_cast<size_t>(r0) * stride];
        const float* b = &I.ring[static_cast<size_t>(r1) * stride];
        const int nch = std::min(channels, ch);
        for (int c = 0; c < nch; ++c) if (dst[c]) dst[c][i] = lerp(a[c], b[c], t);
        for (int c = nch; c < channels; ++c) if (dst[c]) dst[c][i] = 0.0f;

        const double step = (er > 0 && fr > 0) ? (static_cast<double>(fr) / er) : 1.0;
        q += static_cast<int64_t>(step * kFracOne + 0.5);
    }

    pos_.store(q, std::memory_order_release);
    I.readPos.store(curStart + (q >> kFracBits), std::memory_order_release);
    I.curStart.store(curStart, std::memory_order_relaxed);
    applyChannelMix(dst, channels, frames);
    return true;
}

// ---------------------------------------------------------------------------
// Синхронизация метаданных после бесшовного переключения (control-сторона).
// ---------------------------------------------------------------------------
void Player::syncMetaAfterSwitch() {
    Impl& I = *impl_;
    // Освобождение старых снапшотов плейлиста (grace: RT уже не держит).
    {
        std::lock_guard<std::mutex> lk(I.memMtx);
        if (!I.retired.empty()) {
            const auto now = std::chrono::steady_clock::now();
            I.retired.erase(std::remove_if(I.retired.begin(), I.retired.end(),
                [&](const auto& e) {
                    return std::chrono::duration_cast<std::chrono::milliseconds>(now - e.first).count() > 500;
                }), I.retired.end());
        }
    }
    if (!I.switched.exchange(false, std::memory_order_acq_rel)) return;

    // Режим плейлиста в памяти: RT уже переключил memIdx_ на следующий трек.
    if (MemPlaylist* mp = static_cast<MemPlaylist*>(memPl_.load(std::memory_order_acquire))) {
        const int cur = memIdx_.load(std::memory_order_relaxed);
        std::string np;
        std::vector<std::vector<float>> npx;
        int nch = 0, nf = 0, nr = 0;
        if (cur >= 0 && cur < static_cast<int>(mp->slots.size()) && mp->slots[cur].track) {
            const MemTrack& t = *mp->slots[cur].track;
            np = t.path; nch = t.channels; nf = t.frames; nr = t.rate;
            npx = snapPeaks(t);
            if (npx.empty()) npx.assign(static_cast<size_t>(t.channels), std::vector<float>(kPlayerWaveBins, 0.0f));
        }
        channels_.store(nch, std::memory_order_relaxed);
        frames_.store(nf, std::memory_order_relaxed);
        rate_.store(nr, std::memory_order_relaxed);
        if (cur >= 0 && cur < static_cast<int>(mp->slots.size())) {
            curIndex_.store(mp->slots[cur].index, std::memory_order_relaxed);
            const int nxt = [&]() {
                for (int k = cur + 1; k < static_cast<int>(mp->slots.size()); ++k)
                    if (mp->slots[k].track && mp->slots[k].track->valid) return mp->slots[k].index;
                return -1;
            }();
            nextIndex_.store(nxt, std::memory_order_relaxed);
        }
        {
            std::lock_guard<std::mutex> lk(I.metaMtx);
            if (!np.empty()) I.curMeta.path = np;
            I.curMeta.channels = nch; I.curMeta.frames = nf; I.curMeta.rate = nr;
            I.curPeaks = std::move(npx);
        }
        return;
    }

    // Текущие метаданные теперь = то, что было в I.next.
    std::string np;
    {
        std::lock_guard<std::mutex> lk(I.next.pathMtx);
        np = I.next.path;
    }
    std::vector<std::vector<float>> npx;
    {
        std::lock_guard<std::mutex> lk(I.nextPeaksMtx);
        npx = I.nextPeaks;
        I.nextPeaks.clear();
    }
    {
        std::lock_guard<std::mutex> lk(I.metaMtx);
        if (!np.empty()) I.curMeta.path = np;
        // каналы/кадры/частота уже обновлены RT в атомиках channels_/frames_/rate_
        I.curMeta.channels = channels_.load(std::memory_order_relaxed);
        I.curMeta.frames   = frames_.load(std::memory_order_relaxed);
        I.curMeta.rate     = rate_.load(std::memory_order_relaxed);
        if (!npx.empty()) I.curPeaks = npx;
    }
    // Сдвинуть очередь: сегмент, который был «next», стал текущим.
    {
        std::lock_guard<std::mutex> lk(I.qMtx);
        if (!I.queue.empty()) I.queue.erase(I.queue.begin());
    }
    int ni = -1;
    {
        std::lock_guard<std::mutex> lk(I.qMtx);
        if (!I.queue.empty()) ni = I.queue.front().index;
    }
    nextIndex_.store(ni, std::memory_order_relaxed);
    // Декодер должен теперь подготовить СЛЕДУЮЩИЙ (из оставшейся очереди):
    // резет «объявлен» и сигнал, чтобы цикл снова декодировал next.
    {
        std::lock_guard<std::mutex> lk(I.decMtx);
        I.nextDeclared = false;
    }
    I.cmdCv.notify_all();
}

// ---------------------------------------------------------------------------
// Режим «плейлист в памяти»
// ---------------------------------------------------------------------------
namespace {


// Декодировать файл целиком в MemTrack (data + пики). Вызывается потоком-загрузчиком.
bool decodeMemTrack(MemTrack& tr, Player* progress = nullptr) {
    SF_INFO info{};
    SNDFILE* sf = sf_open(tr.path.c_str(), SFM_READ, &info);
    if (!sf) { tr.error = std::string("не удалось открыть файл: ") + sf_strerror(nullptr); return false; }
    const int ch = std::min(info.channels, kPlayerMaxChannels);
    if (ch <= 0 || info.frames <= 0 || info.samplerate <= 0) { sf_close(sf); tr.error = "файл пуст или не аудио"; return false; }
    const sf_count_t total = info.frames;
    if (total > (sf_count_t) INT32_MAX) { sf_close(sf); tr.error = "файл слишком длинный"; return false; }

    // C) Потоковый старт: буфер выделяется под весь файл и публикуется сразу,
    // загрузчик наполняет его блоками (decodedFrames растёт) — RT может играть
    // уже прочитанную часть, не дожидаясь конца файла.
    tr.channels = ch;
    tr.frames   = static_cast<int>(total);
    tr.rate     = info.samplerate;
    tr.valid    = true;
    tr.data.assign(static_cast<size_t>(total) * static_cast<size_t>(ch), 0.0f);
    tr.decodedFrames.store(0, std::memory_order_release);
    tr.decoding.store(true, std::memory_order_release);

    // A) Пики: если есть валидный кэш на диске — берём его (волна видна сразу
    // и не пересчитывается). Иначе считаем по ходу чтения.
    std::vector<std::vector<float>> peaks;
    const bool haveCache = Player::loadPeaksCache(tr.path, ch, peaks);
    if (!haveCache) peaks.assign(static_cast<size_t>(ch), std::vector<float>(kPlayerWaveBins, 0.0f));
    {
        std::lock_guard<std::mutex> lk(tr.peaksMtx);
        tr.peaks = peaks;
    }

    sf_count_t got = 0;
    constexpr int kBlk = 65536;
    while (got < total) {
        const int want = static_cast<int>(std::min<sf_count_t>(kBlk, total - got));
        const sf_count_t n = sf_readf_float(sf, tr.data.data() + static_cast<size_t>(got) * ch, want);
        if (n <= 0) break;
        if (!haveCache) {
            for (sf_count_t f = 0; f < n; ++f) {
                const int64_t gf = got + f;
                int bin = static_cast<int>((gf * kPlayerWaveBins) / total);
                if (bin < 0) bin = 0;
                if (bin >= kPlayerWaveBins) bin = kPlayerWaveBins - 1;
                for (int c = 0; c < ch; ++c) {
                    const float v = std::fabs(tr.data[static_cast<size_t>(gf) * ch + c]);
                    float& m = peaks[static_cast<size_t>(c)][static_cast<size_t>(bin)];
                    if (v > m) m = v > 1.0f ? 1.0f : v;
                }
            }
        }
        got += n;
        tr.decodedFrames.store(static_cast<int>(got), std::memory_order_release);
        if (progress) progress->noteMemDecoded(static_cast<int>(got));
    }
    sf_close(sf);
    tr.decoding.store(false, std::memory_order_release);
    if (got <= 0) {
        tr.error = "не удалось прочитать файл";
        tr.valid = false;
        tr.decodedFrames.store(0, std::memory_order_release);
        return false;
    }
    // Файл мог оказаться короче заголовка — подрезаем.
    if (got < total) {
        tr.frames = static_cast<int>(got);
        tr.data.resize(static_cast<size_t>(got) * static_cast<size_t>(ch));
    }
    if (!haveCache) {
        std::lock_guard<std::mutex> lk(tr.peaksMtx);
        tr.peaks = peaks;
        Player::savePeaksCache(tr.path, ch, peaks);
    }
    tr.ready.store(true, std::memory_order_release);
    return true;
}

} // namespace

void Player::startLoader() {
    if (impl_->loader.joinable()) return;
    impl_->loaderQuit = false;
    impl_->loader = std::thread([this] { loaderLoop(); });
}

void Player::stopLoader() {
    if (!impl_) return;
    {
        std::lock_guard<std::mutex> lk(impl_->loaderMtx);
        impl_->loaderQuit = true;
    }
    impl_->loaderCv.notify_all();
    if (impl_->loader.joinable()) impl_->loader.join();
}

void Player::loaderLoop() {
    Impl& I = *impl_;
    for (;;) {
        if (I.loaderQuit) return;
        std::shared_ptr<MemPlaylist> mp;
        {
            std::lock_guard<std::mutex> lk(I.memMtx);
            mp = I.memPlOwned;
        }
        int idx = -1;
        if (mp) {
            const int n = static_cast<int>(mp->slots.size());
            int cur = memIdx_.load(std::memory_order_relaxed);
            if (cur < 0 || cur >= n) cur = 0;
            for (int k = 0; k < n; ++k) {
                const int i2 = (cur + k) % n;
                const MemSlot& s = mp->slots[static_cast<size_t>(i2)];
                if (!s.track || !s.track->valid) continue;
                if (s.track->ready.load(std::memory_order_acquire)) continue;
                idx = i2;
                break;
            }
        }
        if (idx < 0) {
            std::unique_lock<std::mutex> lk(I.loaderMtx);
            I.loaderCv.wait_for(lk, std::chrono::milliseconds(50), [&] { return I.loaderQuit; });
            continue;
        }
        std::shared_ptr<MemTrack> tr = mp->slots[static_cast<size_t>(idx)].track;
        const bool isCur = (memPl_.load(std::memory_order_acquire) == mp.get() &&
                            memIdx_.load(std::memory_order_relaxed) == idx);
        if (isCur) decoded_.store(0, std::memory_order_relaxed);
        const bool ok = decodeMemTrack(*tr, isCur ? this : nullptr);
        if (!ok) {
            tr->valid = false;
            tr->ready.store(true, std::memory_order_release);
        }
        // Если это всё ещё текущий трек текущего плейлиста — обновить статус для UI.
        if (memPl_.load(std::memory_order_acquire) == mp.get() &&
            memIdx_.load(std::memory_order_relaxed) == idx) {
            if (ok) {
                decoded_.store(tr->frames, std::memory_order_relaxed);
                streamDone_.store(true, std::memory_order_relaxed);
                std::lock_guard<std::mutex> lk(I.metaMtx);
                I.curPeaks = snapPeaks(*tr);
                I.curMeta.path = tr->path;
                I.curMeta.channels = tr->channels;
                I.curMeta.frames = tr->frames;
                I.curMeta.rate = tr->rate;
            } else {
                streamDone_.store(true, std::memory_order_relaxed);
            }
        }
    }
}

void Player::loadPlaylistInMemory(const std::vector<PlayerTrack>& tracks) {
    Impl& I = *impl_;
    auto np = std::make_shared<MemPlaylist>();
    {
        std::lock_guard<std::mutex> lk(I.memMtx);
        for (const auto& t : tracks) {
            MemSlot s;
            s.index = t.index;
            s.autoPlay = t.autoPlay;
            auto it = I.memCache.find(t.path);
            if (it != I.memCache.end()) {
                s.track = it->second;
            } else {
                auto tr = std::make_shared<MemTrack>();
                tr->path = t.path;
                int ch = 0, fr = 0, rt = 0;
                std::string err;
                if (readTrackHeader(t.path, ch, fr, rt, err)) {
                    tr->valid = true; tr->channels = ch; tr->frames = fr; tr->rate = rt;
                    // A) Кэш пиков с диска — волна видна сразу, ещё до декодирования.
                    std::vector<std::vector<float>> pk;
                    if (loadPeaksCache(t.path, ch, pk)) { std::lock_guard<std::mutex> lk(tr->peaksMtx); tr->peaks = std::move(pk); }
                } else {
                    tr->valid = false; tr->error = err;
                }
                I.memCache[t.path] = tr;
                s.track = tr;
            }
            np->slots.push_back(std::move(s));
        }
    }
    playing_.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(I.memMtx);
        if (I.memPlOwned) I.retired.push_back({ std::chrono::steady_clock::now(), I.memPlOwned });
        I.memPlOwned = np;
    }
    memPl_.store(np.get(), std::memory_order_release);
    // Остановить кольцевой декодер: плейлист теперь играет из памяти.
    I.gen.fetch_add(1, std::memory_order_acq_rel);
    {
        std::lock_guard<std::mutex> lk(I.decMtx);
        I.cmdPath.clear();
        I.nextDeclared = false;
    }
    I.cmdCv.notify_all();
    I.spaceCv.notify_all();

    // Первый валидный слот — текущий (позиция 0, пауза).
    int first = -1;
    for (int k = 0; k < static_cast<int>(np->slots.size()); ++k) {
        const MemSlot& s = np->slots[static_cast<size_t>(k)];
        if (s.track && s.track->valid) { first = k; break; }
    }
    if (first >= 0) selectPlaylistTrack(first);
    else {
        memIdx_.store(-1, std::memory_order_relaxed);
        pos_.store(0, std::memory_order_relaxed);
    }
    startLoader();
    I.loaderCv.notify_all();
}

bool Player::selectPlaylistTrack(int idx) {
    Impl& I = *impl_;
    std::shared_ptr<MemPlaylist> mp;
    {
        std::lock_guard<std::mutex> lk(I.memMtx);
        mp = I.memPlOwned;
    }
    if (!mp || idx < 0 || idx >= static_cast<int>(mp->slots.size())) return false;
    const MemSlot& s = mp->slots[static_cast<size_t>(idx)];
    if (!s.track || !s.track->valid) return false;
    const MemTrack& t = *s.track;
    const bool ready = t.ready.load(std::memory_order_acquire);
    playing_.store(false, std::memory_order_release);
    memIdx_.store(idx, std::memory_order_release);
    pos_.store(0, std::memory_order_release);
    segBase_.store(0, std::memory_order_relaxed);
    channels_.store(t.channels, std::memory_order_relaxed);
    frames_.store(t.frames, std::memory_order_relaxed);
    rate_.store(t.rate, std::memory_order_relaxed);
    curIndex_.store(s.index, std::memory_order_relaxed);
    decoded_.store(ready ? t.frames : 0, std::memory_order_relaxed);
    streamDone_.store(ready, std::memory_order_relaxed);
    int nxt = -1;
    for (int k = idx + 1; k < static_cast<int>(mp->slots.size()); ++k) {
        const MemSlot& s2 = mp->slots[static_cast<size_t>(k)];
        if (s2.track && s2.track->valid) { nxt = s2.index; break; }
    }
    nextIndex_.store(nxt, std::memory_order_relaxed);
    I.switched.store(false, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lk(I.metaMtx);
        I.curMeta.path = t.path;
        I.curMeta.channels = t.channels;
        I.curMeta.frames = t.frames;
        I.curMeta.rate = t.rate;
        I.curPeaks = snapPeaks(t);
        if (I.curPeaks.empty())
            I.curPeaks.assign(static_cast<size_t>(t.channels), std::vector<float>(kPlayerWaveBins, 0.0f));
    }
    return true;
}

void Player::unloadPlaylistInMemory() noexcept {
    Impl& I = *impl_;
    if (!memPl_.load(std::memory_order_acquire)) return;
    playing_.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(I.memMtx);
        if (I.memPlOwned) I.retired.push_back({ std::chrono::steady_clock::now(), I.memPlOwned });
        I.memPlOwned.reset();
        I.memCache.clear();
    }
    memPl_.store(nullptr, std::memory_order_release);
    memIdx_.store(-1, std::memory_order_relaxed);
    pos_.store(0, std::memory_order_relaxed);
    channels_.store(0, std::memory_order_relaxed);
    frames_.store(0, std::memory_order_relaxed);
    rate_.store(0, std::memory_order_relaxed);
    decoded_.store(0, std::memory_order_relaxed);
    streamDone_.store(false, std::memory_order_relaxed);
    curIndex_.store(-1, std::memory_order_relaxed);
    nextIndex_.store(-1, std::memory_order_relaxed);
    I.loaderCv.notify_all();
}

bool Player::inPlaylistMode() const noexcept {
    return memPl_.load(std::memory_order_acquire) != nullptr;
}

int Player::playlistCount() const noexcept {
    std::lock_guard<std::mutex> lk(impl_->memMtx);
    return impl_->memPlOwned ? static_cast<int>(impl_->memPlOwned->slots.size()) : 0;
}

int Player::playlistReadyCount() const noexcept {
    std::lock_guard<std::mutex> lk(impl_->memMtx);
    if (!impl_->memPlOwned) return 0;
    int n = 0;
    for (const auto& s : impl_->memPlOwned->slots)
        if (s.track && s.track->valid && s.track->ready.load(std::memory_order_acquire)) ++n;
    return n;
}

int Player::playlistIndex() const noexcept {
    return memIdx_.load(std::memory_order_relaxed);
}

bool Player::waitingForTrack() const noexcept {
    if (!inPlaylistMode()) return false;
    const int cur = memIdx_.load(std::memory_order_relaxed);
    std::lock_guard<std::mutex> lk(impl_->memMtx);
    if (!impl_->memPlOwned || cur < 0 || cur >= static_cast<int>(impl_->memPlOwned->slots.size())) return false;
    const MemSlot& s = impl_->memPlOwned->slots[static_cast<size_t>(cur)];
    if (!s.track || !s.track->valid) return false;
    // C) трек играет по мере чтения — «ждём» только если ещё ничего не прочитано.
    if (s.track->ready.load(std::memory_order_acquire)) return false;
    return s.track->decodedFrames.load(std::memory_order_acquire) <= 0;
}

// RT: чтение из памяти (плейлист). Без блокировок: MemPlaylist и MemTrack
// считаются неизменными, пока висящие в memPl_; освобождение старых —
// control-сторона после grace (syncMetaAfterSwitch).
bool Player::renderMem(MemPlaylist* mp, int frames, float* const* dst, int channels) noexcept {
    Impl& I = *impl_;
    const int nslots = static_cast<int>(mp->slots.size());
    int cur = memIdx_.load(std::memory_order_relaxed);
    if (cur < 0 || cur >= nslots) return false;
    const bool loop = loop_.load(std::memory_order_relaxed);
    const int er = engineRate_.load(std::memory_order_relaxed);
    int64_t q = pos_.load(std::memory_order_relaxed);
    const MemSlot* slot = &mp->slots[static_cast<size_t>(cur)];
    const MemTrack* t = slot->track.get();

    auto silenceRest = [&](int from) {
        for (int c = 0; c < channels; ++c) {
            float* d = dst[c];
            if (d) for (int j = from; j < frames; ++j) d[j] = 0.0f;
        }
    };

    for (int i = 0; i < frames; ++i) {
        if (!t || !t->valid) {
            for (int c = 0; c < channels; ++c) if (dst[c]) dst[c][i] = 0.0f;
            continue;
        }
        // C) Потоковый старт: играем уже прочитанную часть (decodedFrames растёт
        // по ходу чтения), не дожидаясь конца файла.
        const int nFile = t->frames, fr = t->rate, ch = t->channels;
        const int have = (t->ready.load(std::memory_order_acquire))
                             ? nFile
                             : t->decodedFrames.load(std::memory_order_acquire);
        int64_t idx = q >> kFracBits;
        if (idx >= have) {
            // Данных пока нет (файл ещё читается) — тишина, позицию не двигаем.
            if (!t->ready.load(std::memory_order_acquire)) {
                for (int c = 0; c < channels; ++c) if (dst[c]) dst[c][i] = 0.0f;
                continue;
            }
        }
        if (idx >= nFile) {
            // Конец трека.
            if (loop) {
                q = 0; idx = 0;
            } else {
                // Следующий валидный слот (битые пропускаем).
                int nxt = -1;
                for (int k = cur + 1; k < nslots; ++k)
                    if (mp->slots[static_cast<size_t>(k)].track && mp->slots[static_cast<size_t>(k)].track->valid) { nxt = k; break; }
                if (nxt < 0) {
                    // Конец последнего трека.
                    pos_.store(static_cast<int64_t>(nFile) << kFracBits, std::memory_order_release);
                    playing_.store(false, std::memory_order_release);
                    silenceRest(i);
                    return true;
                }
                cur = nxt;
                slot = &mp->slots[static_cast<size_t>(cur)];
                t = slot->track.get();
                memIdx_.store(cur, std::memory_order_relaxed);
                pos_.store(0, std::memory_order_relaxed);
                q = 0;
                channels_.store(t->channels, std::memory_order_relaxed);
                frames_.store(t->frames, std::memory_order_relaxed);
                rate_.store(t->rate, std::memory_order_relaxed);
                curIndex_.store(slot->index, std::memory_order_relaxed);
                {
                    int ni = -1;
                    for (int k = cur + 1; k < nslots; ++k) {
                        const MemSlot& s2 = mp->slots[static_cast<size_t>(k)];
                        if (s2.track && s2.track->valid) { ni = s2.index; break; }
                    }
                    nextIndex_.store(ni, std::memory_order_relaxed);
                }
                const bool ready = t->ready.load(std::memory_order_acquire);
                decoded_.store(ready ? t->frames : 0, std::memory_order_relaxed);
                streamDone_.store(ready, std::memory_order_relaxed);
                I.switched.store(true, std::memory_order_release);
                if (!slot->autoPlay) {
                    // Автопереход на трек с autoPlay=false — остановиться на нём.
                    playing_.store(false, std::memory_order_release);
                    silenceRest(i);
                    return true;
                }
                idx = 0;
                // (C) следующий трек может быть ещё не дочитан — играем то,
                // что уже прочитано (если 0 — тишина на этом сэмпле).
            }
        }
        const int64_t i0 = idx;
        const int64_t i1 = (idx + 1 < have) ? idx + 1 : idx;
        const float tt = static_cast<float>(
            static_cast<double>(q & ((int64_t{1} << kFracBits) - 1)) / kFracOne);
        const float* a = &t->data[static_cast<size_t>(i0) * ch];
        const float* b = &t->data[static_cast<size_t>(i1) * ch];
        const int nch = std::min(channels, ch);
        for (int c = 0; c < nch; ++c) if (dst[c]) dst[c][i] = lerp(a[c], b[c], tt);
        for (int c = nch; c < channels; ++c) if (dst[c]) dst[c][i] = 0.0f;
        const double step = (er > 0 && fr > 0) ? (static_cast<double>(fr) / er) : 1.0;
        q += static_cast<int64_t>(step * kFracOne + 0.5);
    }
    pos_.store(q, std::memory_order_release);
    applyChannelMix(dst, channels, frames);
    return true;
}

} // namespace mixg
