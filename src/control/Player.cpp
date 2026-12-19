// MIX.G — многоканальный файловый плеер. См. Player.h.
#include "control/Player.h"

#include <sndfile.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>

namespace mixg {
namespace {

std::mutex gLoadMtx;   // сериализует load/unload (control-поток)

inline float lerp(float a, float b, float t) noexcept { return a + (b - a) * t; }

} // namespace

std::string Player::name() const {
    std::lock_guard<std::mutex> lk(gLoadMtx);
    return name_;
}

void Player::seek(int frame) noexcept {
    if (frame < 0) frame = 0;
    pos_.store(static_cast<int64_t>(frame) << kFracBits, std::memory_order_release);
}

bool Player::load(const std::string& path, std::string& err) {
    std::lock_guard<std::mutex> lk(gLoadMtx);
    return loadLocked(path, err);
}

void Player::unload() {
    std::lock_guard<std::mutex> lk(gLoadMtx);
    unloadInternal();
}

bool Player::loadLocked(const std::string& path, std::string& err) {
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

    const int ch = info.channels;
    const sf_count_t frames = info.frames;
    auto buf = std::make_shared<PlayerBuffer>();
    buf->channels = ch;
    buf->frames   = static_cast<int>(frames);
    buf->rate     = info.samplerate;
    buf->data.assign(static_cast<size_t>(frames) * static_cast<size_t>(ch), 0.0f);

    // sf_readf_float: кадры в формате float, нормализованные (для целочисленных
    // файлов libsndfile сам масштабирует к [-1, 1]).
    sf_count_t done = 0;
    while (done < frames) {
        const sf_count_t want = std::min<sf_count_t>(frames - done, 4096);
        const sf_count_t got = sf_readf_float(sf, buf->data.data() + static_cast<size_t>(done) * ch, want);
        if (got <= 0) break;
        done += got;
    }
    sf_close(sf);
    if (done <= 0) {
        err = "не удалось прочитать аудиоданные";
        return false;
    }
    buf->frames = static_cast<int>(done);

    // Пики для формы волны: max |x| по бинам на канал (control-поток, один раз).
    buf->peaks.assign(static_cast<size_t>(ch), std::vector<float>(kPlayerWaveBins, 0.0f));
    for (int c = 0; c < ch; ++c) {
        auto& pk = buf->peaks[static_cast<size_t>(c)];
        for (int b = 0; b < kPlayerWaveBins; ++b) {
            const int f0 = static_cast<int>((static_cast<int64_t>(b) * buf->frames) / kPlayerWaveBins);
            const int f1 = static_cast<int>((static_cast<int64_t>(b + 1) * buf->frames) / kPlayerWaveBins);
            float m = 0.0f;
            for (int f = f0; f < f1; ++f) {
                const float v = std::fabs(buf->data[static_cast<size_t>(f) * ch + c]);
                if (v > m) m = v;
            }
            pk[static_cast<size_t>(b)] = m > 1.0f ? 1.0f : m;
        }
    }

    const int loadedFrames = buf->frames;
    const int loadedRate   = buf->rate;
    // Публикация: RT возьмёт указатель атомарно. Старый буфер освободится,
    // когда его «додержит» последний RT-блок (shared_ptr).
    {
        std::shared_ptr<const PlayerBuffer> nb = buf;
        std::atomic_store_explicit(&constBuf_, nb, std::memory_order_release);
    }
    buf_ = std::move(buf);
    channels_.store(ch, std::memory_order_relaxed);
    frames_.store(loadedFrames, std::memory_order_relaxed);
    rate_.store(loadedRate, std::memory_order_relaxed);
    name_ = path;
    pos_.store(0, std::memory_order_release);
    playing_.store(false, std::memory_order_release);
    return true;
}

void Player::unloadInternal() {
    auto empty = std::make_shared<PlayerBuffer>();
    std::shared_ptr<const PlayerBuffer> ce = empty;
    std::atomic_store_explicit(&constBuf_, ce, std::memory_order_release);
    buf_ = std::move(empty);
    channels_.store(0, std::memory_order_relaxed);
    frames_.store(0, std::memory_order_relaxed);
    rate_.store(0, std::memory_order_relaxed);
    name_.clear();
    pos_.store(0, std::memory_order_release);
    playing_.store(false, std::memory_order_release);
}

bool Player::render(int frames, float* const* dst, int channels) noexcept {
    if (!playing_.load(std::memory_order_acquire)) return false;
    std::shared_ptr<const PlayerBuffer> pb =
        std::atomic_load_explicit(&constBuf_, std::memory_order_acquire);
    const PlayerBuffer* b = pb.get();
    if (!b || b->channels <= 0 || b->frames <= 0 || channels <= 0) return false;
    const int nch = std::min(channels, b->channels);
    const int nFile = b->frames;
    const int er = engineRate_.load(std::memory_order_relaxed);
    const int fr = b->rate > 0 ? b->rate : er;
    // Сколько кадров файла приходится на кадр движка (фикс. точка 32.32).
    const double step = (er > 0 && fr > 0) ? (static_cast<double>(fr) / er) : 1.0;
    const int64_t stepQ = static_cast<int64_t>(step * kFracOne + 0.5);
    const bool loop = loop_.load(std::memory_order_relaxed);

    int64_t q = pos_.load(std::memory_order_relaxed);
    const int64_t endQ = static_cast<int64_t>(nFile) << kFracBits;

    for (int i = 0; i < frames; ++i) {
        if (q >= endQ) {
            if (!loop) {
                // Конец файла: нулим остаток и останавливаемся.
                for (int c = 0; c < channels; ++c) {
                    float* d = dst[c];
                    if (d) for (int j = i; j < frames; ++j) d[j] = 0.0f;
                }
                pos_.store(endQ, std::memory_order_release);
                playing_.store(false, std::memory_order_release);
                return true;
            }
            q -= endQ;   // зацикливание (шаг ≤ кадра файла — один раз достаточно)
            if (q < 0) q = 0;
        }
        const int idx = static_cast<int>(q >> kFracBits);
        const float t = static_cast<float>(static_cast<double>(q & ((int64_t{1} << kFracBits) - 1)) / kFracOne);
        const int idx2 = idx + 1 < nFile ? idx + 1 : (loop ? 0 : idx);
        for (int c = 0; c < nch; ++c) {
            const float* s = b->data.data();
            const float a = s[static_cast<size_t>(idx) * b->channels + c];
            const float bb = (idx2 == idx) ? a : s[static_cast<size_t>(idx2) * b->channels + c];
            if (dst[c]) dst[c][i] = lerp(a, bb, t);
        }
        for (int c = nch; c < channels; ++c) if (dst[c]) dst[c][i] = 0.0f;
        q += stepQ;
    }
    pos_.store(q, std::memory_order_release);
    return true;
}

} // namespace mixg
