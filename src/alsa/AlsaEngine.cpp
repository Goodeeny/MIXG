#include "alsa/AlsaEngine.h"
#include "core/Dsp.h"

#include <alsa/asoundlib.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <thread>

namespace mixg {

namespace {

struct FmtPlan {
    snd_pcm_format_t pcmFmt = SND_PCM_FORMAT_FLOAT_LE;
    bool  directFloat = true;    // можно писать/читать float* без конвертации
    int   bytes = 4;
};

FmtPlan chooseFormat(snd_pcm_t* pcm, bool mmap) {
    FmtPlan p;
    // Предпочтительный: float, non-interleaved.
    p.pcmFmt = SND_PCM_FORMAT_FLOAT_LE;
    p.directFloat = true;
    p.bytes = 4;
    (void)pcm;
    (void)mmap;
    return p;
}

} // namespace

AlsaEngine::AlsaEngine() = default;

AlsaEngine::~AlsaEngine() { close(); }

bool AlsaEngine::open(const Config& cfg, std::string& err) {
    if (running_.load()) { err = "already running"; return false; }
    cfg_ = cfg;
    if (!openPcm()) {
        err = "cannot open ALSA PCM (" + cfg_.pcmIn + " / " + cfg_.pcmOut + ")";
        return false;
    }
    inCh_ = static_cast<unsigned>(cfg_.inCh);
    outCh_ = static_cast<unsigned>(cfg_.outCh);
    period_ = cfg_.period;

    inData_.assign(static_cast<size_t>(inCh_) * cfg_.period, 0.0f);
    outData_.assign(static_cast<size_t>(outCh_) * cfg_.period, 0.0f);
    inPtr_.resize(inCh_);
    outPtr_.resize(outCh_);
    for (unsigned c = 0; c < inCh_; ++c) inPtr_[c] = inData_.data() + c * cfg_.period;
    for (unsigned c = 0; c < outCh_; ++c) outPtr_[c] = outData_.data() + c * cfg_.period;

    return true;
}

bool AlsaEngine::openPcm() {
    const int rate = cfg_.rate;

    // --- Output ---
    snd_pcm_hw_params_t* hwp = nullptr;
    snd_pcm_hw_params_alloca(&hwp);
    if (snd_pcm_open(&play_, cfg_.pcmOut.c_str(), SND_PCM_STREAM_PLAYBACK, SND_PCM_NONBLOCK) < 0) {
        play_ = nullptr;
        return false;
    }
    if (snd_pcm_hw_params_any(play_, hwp) < 0) return false;
    snd_pcm_hw_params_set_access(play_, hwp, SND_PCM_ACCESS_RW_NONINTERLEAVED);
    snd_pcm_hw_params_set_format(play_, hwp, SND_PCM_FORMAT_FLOAT_LE);
    unsigned nch = static_cast<unsigned>(cfg_.outCh);
    snd_pcm_hw_params_set_channels_near(play_, hwp, &nch);
    unsigned r = static_cast<unsigned>(rate);
    snd_pcm_hw_params_set_rate_near(play_, hwp, &r, nullptr);
    snd_pcm_uframes_t per = cfg_.period;
    int dir = 1;
    snd_pcm_hw_params_set_period_size_near(play_, hwp, &per, &dir);
    unsigned nper = cfg_.periods;
    snd_pcm_hw_params_set_periods_near(play_, hwp, &nper, nullptr);

    snd_pcm_hw_params(play_, hwp);

    // software params: no-stop не нужен, но xrun → восстанавливаем сами.
    snd_pcm_sw_params_t* swp = nullptr;
    snd_pcm_sw_params_alloca(&swp);
    snd_pcm_sw_params_current(play_, swp);
    snd_pcm_sw_params_set_start_threshold(play_, swp, per * 2);
    snd_pcm_sw_params_set_avail_min(play_, swp, per);
    snd_pcm_sw_params(play_, swp);
    snd_pcm_prepare(play_);

    // --- Input (если нужен; для dev по умолчанию 'default' может не открыться в duplex) ---
    if (cfg_.capture) {
        snd_pcm_hw_params_t* chp = nullptr;
        snd_pcm_hw_params_alloca(&chp);
        if (snd_pcm_open(&capt_, cfg_.pcmIn.c_str(), SND_PCM_STREAM_CAPTURE, SND_PCM_NONBLOCK) >= 0) {
            if (snd_pcm_hw_params_any(capt_, chp) >= 0) {
                snd_pcm_hw_params_set_access(capt_, chp, SND_PCM_ACCESS_RW_NONINTERLEAVED);
                snd_pcm_hw_params_set_format(capt_, chp, SND_PCM_FORMAT_FLOAT_LE);
                unsigned chin = static_cast<unsigned>(cfg_.inCh);
                snd_pcm_hw_params_set_channels_near(capt_, chp, &chin);
                unsigned rr = static_cast<unsigned>(rate);
                snd_pcm_hw_params_set_rate_near(capt_, chp, &rr, nullptr);
                snd_pcm_uframes_t cper = cfg_.period;
                int cdir = 1;
                snd_pcm_hw_params_set_period_size_near(capt_, chp, &cper, &cdir);
                unsigned cnper = cfg_.periods;
                snd_pcm_hw_params_set_periods_near(capt_, chp, &cnper, nullptr);
                snd_pcm_hw_params(capt_, chp);

                snd_pcm_sw_params_t* csw = nullptr;
                snd_pcm_sw_params_alloca(&csw);
                snd_pcm_sw_params_current(capt_, csw);
                snd_pcm_sw_params_set_start_threshold(capt_, csw, 1);
                snd_pcm_sw_params_set_avail_min(capt_, csw, cper);
                snd_pcm_sw_params(capt_, csw);
                snd_pcm_prepare(capt_);
            } else {
                snd_pcm_close(capt_); capt_ = nullptr;
            }
        }
    }

    period_ = per;
    return true;
}

void AlsaEngine::closePcm() {
    if (capt_) { snd_pcm_close(capt_); capt_ = nullptr; }
    if (play_) { snd_pcm_close(play_); play_ = nullptr; }
}

void AlsaEngine::close() { stop(); closePcm(); }

void AlsaEngine::start() {
    if (!play_ || running_.load()) return;
    quit_.store(false);
    running_.store(true);
    std::thread([this] { threadMain(); }).detach();
}

void AlsaEngine::stop() {
    if (!running_.load()) return;
    quit_.store(true);
    while (running_.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

int AlsaEngine::recoverDevice(int err) {
    if (play_) {
        if (err == -EPIPE || err == -ESTRPIPE || err == -EBADFD) {
            snd_pcm_prepare(play_);
        }
    }
    if (capt_) {
        int e = snd_pcm_recover(capt_, err, 1);
        (void)e;
    }
    return 0;
}

void AlsaEngine::threadMain() {
    setupFpu();
    using clk = std::chrono::steady_clock;

    while (!quit_.load()) {
        const auto t0 = clk::now();

        // Чтение входов (асинхронно: не критично, если отстаём на кадр).
        if (capt_) {
            snd_pcm_sframes_t n = static_cast<snd_pcm_sframes_t>(period_);
            int err;
            if ((err = snd_pcm_readn(capt_, reinterpret_cast<void**>(inPtr_.data()), period_)) != static_cast<int>(period_)) {
                recoverDevice(err < 0 ? err : -EPIPE);
                for (auto* p : inPtr_) std::memset(p, 0, period_ * sizeof(float));
            }
            (void)n;
        } else {
            for (auto* p : inPtr_) std::memset(p, 0, period_ * sizeof(float));
        }

        // Обработка.
        if (callback_) {
            callback_(inPtr_.data(), static_cast<int>(inCh_), outPtr_.data(), static_cast<int>(outCh_), static_cast<int>(period_));
        }

        // Запись выходов.
        if (play_) {
            snd_pcm_sframes_t n = static_cast<snd_pcm_sframes_t>(period_);
            int err = snd_pcm_writen(play_, reinterpret_cast<void**>(outPtr_.data()), period_);
            if (err != static_cast<int>(period_)) {
                if (err < 0) recoverDevice(err);
                stats_.xruns++;
            }
        }

        // Сбор статистики.
        const auto t1 = clk::now();
        const auto us = std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count();
        stats_.blocks++;
        if (static_cast<uint64_t>(us) > stats_.maxProcUs) stats_.maxProcUs = static_cast<uint64_t>(us);
        stats_.avgProcUs = stats_.avgProcUs * 0.995 + static_cast<double>(us) * 0.005;
        const double budget = 1.0e6 * static_cast<double>(period_) / static_cast<double>(cfg_.rate);
        stats_.dspLoadPct = 100.0 * stats_.avgProcUs / std::max(1.0, budget);
    }

    running_.store(false, std::memory_order_release);
}

AlsaEngine::Stats AlsaEngine::stats() const noexcept {
    return stats_;
}

std::vector<std::string> AlsaEngine::enumerateDevices() {
    std::vector<std::string> out;
    void** hints = nullptr;
    if (snd_device_name_hint(-1, "pcm", &hints) != 0) return out;
    for (void** h = hints; h && *h; ++h) {
        char* name = snd_device_name_get_hint(*h, "NAME");
        char* ioid = snd_device_name_get_hint(*h, "IOID");
        if (name) {
            const bool want = (!ioid) || (std::strcmp(ioid, "Input") == 0 || std::strcmp(ioid, "Output") == 0);
            if (want) out.emplace_back(name);
        }
        if (name) free(name);
        if (ioid) free(ioid);
    }
    snd_device_name_free_hint(hints);
    return out;
}

} // namespace mixg
