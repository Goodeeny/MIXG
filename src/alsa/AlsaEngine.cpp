#include "alsa/AlsaEngine.h"
#include "core/Dsp.h"

#include <alsa/asoundlib.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

// RT-обвязка: mlockall, SCHED_FIFO, affinity (Linux).
#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>
#include <unistd.h>

namespace mixg {

namespace {

// Заблокировать память процесса: в RT-цикле не должно быть page faults
// (mlockall — стандартный шаг живой консоли).
void tryLockMemory() {
    if (mlockall(MCL_CURRENT | MCL_FUTURE) != 0) {
        // Не фатально (нужен CAP_IPC_LOCK или ulimit -l unlimited),
        // но пишем в stderr, чтобы это было видно на стенде.
        std::fprintf(stderr, "mixg: mlockall failed (%s) — RT memory not locked\n",
                     std::strerror(errno));
    }
}

// Перевести текущий поток в SCHED_FIFO (нужен CAP_SYS_NICE / rtprio).
void tryRealtime(int prio) {
    sched_param sp{};
    sp.sched_priority = prio;
    const int rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    if (rc != 0) {
        std::fprintf(stderr, "mixg: SCHED_FIFO prio %d failed: %s — running normal prio\n",
                     prio, std::strerror(rc));
    }
}

// Единственный формат на горячем пути: float32, non-interleaved.
constexpr snd_pcm_format_t kPcmFormat = SND_PCM_FORMAT_FLOAT_LE;

// Период RT-цикла. Девайс может навязать свой (hw:R4 — минимум 8, plug — 1024),
// тогда работаем по его периоду и конвертируем кадры промежуточным float-слоем.
constexpr unsigned kMaxDevicePeriod = 8192;

// "hw:CARD=X,DEV=0" → "plughw:CARD=X,DEV=0". Другие имена не трогаем:
// у "default"/"sysdefault" plug-слой уже встроен.
std::string plugNameFor(const std::string& name) {
    if (name.rfind("hw:", 0) != 0) return {};
    return "plughw:" + name.substr(3);
}

} // namespace

AlsaEngine::AlsaEngine() = default;

AlsaEngine::~AlsaEngine() { close(); }

bool AlsaEngine::open(const Config& cfg, std::string& err) {
    if (running_.load()) { err = "already running"; return false; }
    cfg_ = cfg;
    // Пустое имя входа — значит без захвата: на сцене бывает выход-only.
    cfg_.capture = !cfg_.pcmIn.empty();

    // Буферы известны заранее — даже если устройство не открылось,
    // поток должен уметь стартовать и ждать его появления.
    inCh_ = static_cast<unsigned>(cfg_.inCh);
    outCh_ = static_cast<unsigned>(cfg_.outCh);
    period_ = cfg_.period;

    inData_.assign(static_cast<size_t>(inCh_) * cfg_.period, 0.0f);
    outData_.assign(static_cast<size_t>(outCh_) * cfg_.period, 0.0f);
    inPtr_.resize(inCh_);
    outPtr_.resize(outCh_);
    for (unsigned c = 0; c < inCh_; ++c) inPtr_[c] = inData_.data() + c * cfg_.period;
    for (unsigned c = 0; c < outCh_; ++c) outPtr_[c] = outData_.data() + c * cfg_.period;

    if (!openPcm()) {
        closePcm();
        deviceLost_.store(true, std::memory_order_relaxed);
        stats_.deviceLost = true;
        err = "cannot open ALSA PCM (in: " +
              (cfg_.capture && !cfg_.pcmIn.empty() ? cfg_.pcmIn : std::string("none")) +
              ", out: " + cfg_.pcmOut + "); will keep trying in background";
        return false;
    }
    return true;
}

bool AlsaEngine::openPcm() {
    const unsigned rate = cfg_.rate;
    snd_pcm_uframes_t per = 0;

    // Для hw: без native-FLOAT пробуем plughw: — libasound сам сконвертирует
    // формат. Это лучше, чем отказ: на живой сцене важнее звук, чем идеальная
    // цепочка без конверсии (при plug-слое период может вырасти).
    auto openWithFallback = [&](snd_pcm_t*& pcm, const std::string& name, bool playback,
                                unsigned& chOut, snd_pcm_uframes_t& perOut,
                                bool& convertOut) -> bool {
        if (openStream(pcm, name, rate, playback, chOut, perOut, convertOut)) return true;
        const std::string plug = plugNameFor(name);
        if (plug.empty()) return false;
        // Важно: plughw — это уже конвертирующий слой, режим direct для него
        // неприменим (именно он требовал ровно FLOAT+NI и отклонял открытие).
        const bool savedDirect = cfg_.direct;
        cfg_.direct = false;
        const bool ok = openStream(pcm, plug, rate, playback, chOut, perOut, convertOut);
        cfg_.direct = savedDirect;
        if (ok) {
            // Статус должен показывать реально открытое устройство.
            if (playback) cfg_.pcmOut = plug; else cfg_.pcmIn = plug;
        }
        return ok;
    };

    if (!openWithFallback(play_, cfg_.pcmOut, /*playback=*/true, outCh_, per, outConvert_)) {
        closePcm();
        return false;
    }
    period_ = per;

    if (cfg_.capture && !cfg_.pcmIn.empty()) {
        snd_pcm_uframes_t cper = 0;
        // Вход опционален: без него микшер работает как воспроизводящий.
        if (!openWithFallback(capt_, cfg_.pcmIn, /*playback=*/false, inCh_, cper, inConvert_)) {
            capt_ = nullptr;
            inCh_ = 0;
        }
    }

    cfg_.inCh = static_cast<int>(inCh_);
    cfg_.outCh = static_cast<int>(outCh_);
    allocateBuffers();
    return true;
}

bool AlsaEngine::openStream(snd_pcm_t*& pcm, const std::string& name, unsigned rate,
                            bool playback, unsigned& ch, snd_pcm_uframes_t& period,
                            bool& convertFrames) {
    const auto stream = playback ? SND_PCM_STREAM_PLAYBACK : SND_PCM_STREAM_CAPTURE;
    convertFrames = false;

    snd_pcm_hw_params_t* hwp = nullptr;
    snd_pcm_hw_params_alloca(&hwp);

    if (snd_pcm_open(&pcm, name.c_str(), stream, 0) < 0) {
        pcm = nullptr;
        return false;
    }

    // Любой неуспех после open обязан закрыть хэндл: иначе карта остаётся
    // занятой, и fallback на plughw: получает EBUSY и звука нет совсем.
    auto fail = [&]() -> bool {
        if (pcm) { snd_pcm_close(pcm); pcm = nullptr; }
        return false;
    };

    if (snd_pcm_hw_params_any(pcm, hwp) < 0) {
        return fail();
    }

    // Приоритет — MMAP_NONINTERLEAVED (zero-copy прямо в DMA-буфер, без
    // syscall'а чтения/записи). Если устройство не умеет — откат на RW.
    bool useMmap = snd_pcm_hw_params_set_access(
                       pcm, hwp, SND_PCM_ACCESS_MMAP_NONINTERLEAVED) == 0;
    if (!useMmap) {
        snd_pcm_hw_params_any(pcm, hwp);   // hwp могла измениться
        snd_pcm_hw_params_set_access(pcm, hwp, SND_PCM_ACCESS_RW_NONINTERLEAVED);
    }
    snd_pcm_hw_params_set_format(pcm, hwp, kPcmFormat);

    unsigned nch = static_cast<unsigned>(playback ? cfg_.outCh : cfg_.inCh);
    snd_pcm_hw_params_set_channels_near(pcm, hwp, &nch);
    unsigned r = rate;
    snd_pcm_hw_params_set_rate_near(pcm, hwp, &r, nullptr);

    snd_pcm_uframes_t per = cfg_.period;
    int dir = 1;
    snd_pcm_hw_params_set_period_size_near(pcm, hwp, &per, &dir);
    unsigned nper = cfg_.periods;
    snd_pcm_hw_params_set_periods_near(pcm, hwp, &nper, nullptr);

    if (snd_pcm_hw_params(pcm, hwp) < 0) {
        return fail();
    }

    // Фактические параметры могут отличаться от запрошенных — от них зависит
    // размер буферов и шаг чтения/записи.
    unsigned actualCh = 0, actualRate = 0;
    snd_pcm_hw_params_get_channels(hwp, &actualCh);
    snd_pcm_hw_params_get_rate(hwp, &actualRate, nullptr);
    snd_pcm_hw_params_get_period_size(hwp, &period, nullptr);

    // ГЛАВНАЯ проверка: с каким форматом и доступом устройство реально открылось.
    // Устройство без поддержки FLOAT (например, hw:CARD=HID) принимает запрос
    // на несовместимые set_* «вхолостую», а затем требует S16/S32 в записи —
    // это давало молчаливый отказ на каждом блоке (миллионы xrun) вместо
    // понятной ошибки. Здесь это отсекается на открытии.
    snd_pcm_format_t actualFormat = SND_PCM_FORMAT_UNKNOWN;
    snd_pcm_hw_params_get_format(hwp, &actualFormat);
    snd_pcm_access_t actualAccess = SND_PCM_ACCESS_RW_INTERLEAVED;
    snd_pcm_hw_params_get_access(hwp, &actualAccess);
    const bool accMMAP = actualAccess == SND_PCM_ACCESS_MMAP_NONINTERLEAVED;
    const bool accRW   = actualAccess == SND_PCM_ACCESS_RW_NONINTERLEAVED;
    if (actualFormat != kPcmFormat || (!accMMAP && !accRW)) {
        if (cfg_.direct) {
            // Прямой режим требует ровно float/NI — отказываемся честно,
            // чтобы вызывающий выбрал plug-слой.
            return fail();
        }
        // Через plug-слой libasound конвертирует сам — формат не наш, но
        // данные мы всё равно отдаём как float+NI от своего имени.
        if (!accMMAP && !accRW) return fail();
    }
    useMmap = accMMAP;

    if (actualCh == 0 || actualCh > 256 || period == 0 || period > kMaxDevicePeriod) {
        return fail();
    }
    if (actualRate && actualRate != rate) {
        // Отказываемся молча ресемплировать на RT-потоке: libasound не умеет
        // качественно и дёшево, а задержка станет неопределимой.
        return fail();
    }

    ch = actualCh;
    convertFrames = !useMmap;   // staging нужен только для RW-доступа

    snd_pcm_sw_params_t* swp = nullptr;
    snd_pcm_sw_params_alloca(&swp);
    snd_pcm_sw_params_current(pcm, swp);
    // Для mmap буфер уже готов; start_threshold = период — минимум задержки.
    snd_pcm_sw_params_set_start_threshold(pcm, swp,
        playback ? (useMmap ? period : static_cast<snd_pcm_uframes_t>(period * nper)) : 1);
    snd_pcm_sw_params_set_avail_min(pcm, swp, period);
    snd_pcm_sw_params(pcm, swp);
    snd_pcm_prepare(pcm);
    if (playback) outMmap_ = useMmap; else inMmap_ = useMmap;
    std::fprintf(stderr, "mixg: %s %s %s/%uch period %lu\n",
                 playback ? "out" : "in", name.c_str(),
                 useMmap ? "mmap" : "rw", actualCh,
                 static_cast<unsigned long>(period));
    return true;
}

// Zero-copy через mmap (non-interleaved): snd_pcm_mmap_readn/writen сами
// делают begin/commit над DMA-буфером. Перед вызовом — snd_pcm_wait
// (блокирующее ожидание готовности периода, без syscall read/write).
snd_pcm_sframes_t AlsaEngine::mmapRead(snd_pcm_t* pcm, float* const* dst, unsigned ch,
                                       snd_pcm_uframes_t n) {
    (void)ch;
    const int rc = snd_pcm_wait(pcm, 1000);
    if (rc < 0) return static_cast<snd_pcm_sframes_t>(rc);
    return snd_pcm_mmap_readn(pcm, reinterpret_cast<void**>(const_cast<float**>(dst)), n);
}

snd_pcm_sframes_t AlsaEngine::mmapWrite(snd_pcm_t* pcm, float* const* src, unsigned ch,
                                        snd_pcm_uframes_t n) {
    (void)ch;
    const int rc = snd_pcm_wait(pcm, 1000);
    if (rc < 0) return static_cast<snd_pcm_sframes_t>(rc);
    return snd_pcm_mmap_writen(pcm, reinterpret_cast<void**>(const_cast<float**>(src)), n);
}

void AlsaEngine::allocateBuffers() {
    // Буферы всегда под RT-период (cfg_.period). Девайс может требовать
    // больший период: тогда в dequeue/enqueue используется промежуточный
    // float-слой и берётся/отдаётся столько кадров, сколько реально нужно.
    const size_t n = static_cast<size_t>(cfg_.period);
    inData_.assign(static_cast<size_t>(inCh_) * n, 0.0f);
    outData_.assign(static_cast<size_t>(outCh_) * n, 0.0f);
    inPtr_.resize(inCh_);
    outPtr_.resize(outCh_);
    for (unsigned c = 0; c < inCh_; ++c) inPtr_[c] = inData_.data() + static_cast<size_t>(c) * n;
    for (unsigned c = 0; c < outCh_; ++c) outPtr_[c] = outData_.data() + static_cast<size_t>(c) * n;

    // Промежуточный слой для устройств с периодом > RT-периода.
    if (period_ > cfg_.period) {
        inStaging_.assign(static_cast<size_t>(inCh_) * period_, 0.0f);
        outStaging_.assign(static_cast<size_t>(outCh_) * period_, 0.0f);
        inStagePtr_.resize(inCh_);
        outStagePtr_.resize(outCh_);
        for (unsigned c = 0; c < inCh_; ++c)
            inStagePtr_[c] = inStaging_.data() + static_cast<size_t>(c) * period_;
        for (unsigned c = 0; c < outCh_; ++c)
            outStagePtr_[c] = outStaging_.data() + static_cast<size_t>(c) * period_;
    }
}

void AlsaEngine::closePcm() {
    if (capt_) { snd_pcm_close(capt_); capt_ = nullptr; }
    if (play_) { snd_pcm_close(play_); play_ = nullptr; }
}

void AlsaEngine::close() { stop(); closePcm(); }

void AlsaEngine::start() {
    if (running_.load()) return;
    // После ручной остановки флаг потери мог остаться от прошлой ошибки.
    // Без сброса поток сразу ушёл бы в режим ожидания и «не запускался»,
    // хотя устройство свободно.
    deviceLost_.store(false, std::memory_order_relaxed);
    stats_.deviceLost = false;

    // Хэндлов нет после close() — открываем заново.
    if (!play_) {
        if (!openPcm()) {
            deviceLost_.store(true, std::memory_order_relaxed);
            stats_.deviceLost = true;
        }
    }
    quit_.store(false);
    running_.store(true);

    // RT-обвязка один раз на запуск движка (Этап 1): память + тишина page faults.
    if (cfg_.mlock) tryLockMemory();

    std::thread([this] {
        if (cfg_.rtPrio) tryRealtime(cfg_.rtNice);
        threadMain();
    }).detach();
}

void AlsaEngine::stop() {
    if (!running_.load()) return;
    quit_.store(true);
    while (running_.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

int AlsaEngine::recoverDevice(int err) {
    // -EPIPE: xrun, -ESTRPIPE: suspend, -EBADFD: неверное состояние.
    // Всё это лечится prepare/resume. ВАЖНО: на plughw+XR18 snd_pcm_recover
    // после underrun может вернуть EBUSY, не сделав prepare — поэтому при
    // неудаче явно drop+prepare (это и есть штатная нормализация после xrun).
    const bool known = (err == -EPIPE || err == -ESTRPIPE || err == -EBADFD);
    if (!known) return 1;      // не наша ошибка — сигнал «не смогли»

    auto fix = [](snd_pcm_t* pcm) -> bool {
        if (!pcm) return true;
        if (snd_pcm_recover(pcm, -EPIPE, 1) < 0) {
            snd_pcm_drop(pcm);
            if (snd_pcm_prepare(pcm) < 0) return false;
        }
        return true;
    };
    bool ok = true;
    if (play_) ok = fix(play_) && ok;
    if (capt_) ok = fix(capt_) && ok;
    return ok ? 0 : -1;
}

// Ошибки, означающие «устройства больше нет» — их нельзя вылечить recover'ом.
// ВАЖНО: EBUSY здесь не фатален — он бывает при recover после xrun
// (проверено на XR18/plughw при 64 семплах). Фатальность EBUSY уместна только
// при ОТКРЫТИИ устройства, а не при восстановлении потока.
static bool isFatalDeviceError(int err) {
    return err == -ENODEV || err == -EBADFD || err == -ENOENT || err == -EIO;
}

void AlsaEngine::markLost() {
    // Закрываем мёртвые хэндлы один раз: дальше цикл входит в режим ожидания.
    if (play_ || capt_) closePcm();
    deviceLost_.store(true, std::memory_order_relaxed);
    stats_.deviceLost = true;
}

bool AlsaEngine::tryReopen() {
    // Открываем заново теми же параметрами. Вызывается не чаще раза в секунду.
    if (!openPcm()) {
        closePcm();
        return false;
    }
    deviceLost_.store(false, std::memory_order_relaxed);
    stats_.deviceLost = false;
    stats_.reconnects++;
    // Сбрасываем пик, чтобы не тащить задержку от старого девайса.
    stats_.maxProcUs = 0;
    return true;
}

void AlsaEngine::threadMain() {
    setupFpu();
    using clk = std::chrono::steady_clock;

    // Конечный автомат:
    //   WORK  — читаем / обрабатываем / пишем
    //   LOST  — устройства нет: спим 1 с и пробуем открыть заново
    //
    // Раньше при отключении USB цикл крутился вхолостую, накручивая миллионы
    // ложных xrun, и после возврата устройства уже не восстанавливался.
    auto lastReopen = clk::now() - std::chrono::seconds(5);

    while (!quit_.load()) {
        // --- LOST: ждём возвращения устройства ---
        if (deviceLost_.load(std::memory_order_relaxed)) {
            const auto now = clk::now();
            if (now - lastReopen >= std::chrono::seconds(1)) {
                lastReopen = now;
                tryReopen();
            }
            // Пока карты нет, DSP всё равно выполняется на тишине: иначе
            // параметры плагинов не доходят (события забирает process()),
            // а при возврате устройства оно вступает в силу с опозданием.
            // Темп держим по номинальному периоду — без реального драйвера
            // блокирующего ожидания нет.
            if (callback_ && !quit_.load()) {
                for (auto* p : inPtr_) std::memset(p, 0, cfg_.period * sizeof(float));
                for (auto* p : outPtr_) std::memset(p, 0, cfg_.period * sizeof(float));
                const auto t0 = clk::now();
                callback_(inPtr_.data(), static_cast<int>(inCh_), outPtr_.data(),
                          static_cast<int>(outCh_), static_cast<int>(cfg_.period));
                const auto t1 = clk::now();
                const auto us =
                    std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count();
                stats_.blocks++;
                if (static_cast<uint64_t>(us) > stats_.maxProcUs)
                    stats_.maxProcUs = static_cast<uint64_t>(us);
                stats_.avgProcUs = stats_.avgProcUs * 0.995 + static_cast<double>(us) * 0.005;
                const double budget = 1.0e6 * static_cast<double>(cfg_.period) /
                                      static_cast<double>(cfg_.rate);
                stats_.dspLoadPct = 100.0 * stats_.avgProcUs / std::max(1.0, budget);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }

        // --- WORK: обычный цикл ---
        bool lostNow = false;

        // Шаг 1. Чтение.
        //  mmap: zero-copy areas → наш буфер, commit (без syscall readi).
        //  RW:   блокирующий readn (staging при несовпадении периода).
        bool haveStagingIn = (period_ > cfg_.period && !inStagePtr_.empty());

        if (capt_ && inMmap_) {
            const snd_pcm_uframes_t want = static_cast<snd_pcm_uframes_t>(cfg_.period);
            const snd_pcm_sframes_t got = mmapRead(capt_, inPtr_.data(), inCh_, want);
            if (got < 0) {
                const int e = static_cast<int>(got);
                if (isFatalDeviceError(e) || recoverDevice(e) < 0) lostNow = true;
                else { stats_.xruns++; for (auto* p : inPtr_) std::memset(p, 0, cfg_.period * sizeof(float)); }
            } else if (got < static_cast<snd_pcm_sframes_t>(want)) {
                for (unsigned c = 0; c < inCh_; ++c)
                    std::memset(inPtr_[c] + got, 0, static_cast<size_t>(want - got) * sizeof(float));
            }
            haveStagingIn = false;
        } else if (capt_) {
            auto* dst = (haveStagingIn ? inStagePtr_ : inPtr_).data();
            const snd_pcm_uframes_t want = haveStagingIn ? period_
                                                         : static_cast<snd_pcm_uframes_t>(cfg_.period);
            const snd_pcm_sframes_t err = snd_pcm_readn(capt_, reinterpret_cast<void**>(dst), want);
            if (err < 0) {
                const int e = static_cast<int>(err);
                if (isFatalDeviceError(e) || recoverDevice(e) < 0) {
                    lostNow = true;
                } else {
                    stats_.xruns++;
                    for (auto* p : inPtr_) std::memset(p, 0, cfg_.period * sizeof(float));
                }
                haveStagingIn = false;
            } else if (err < static_cast<snd_pcm_sframes_t>(want)) {
                for (unsigned c = 0; c < inCh_; ++c) {
                    float* base = haveStagingIn ? inStagePtr_[c] : inPtr_[c];
                    std::memset(base + err, 0, static_cast<size_t>(want - err) * sizeof(float));
                }
            }
        } else {
            for (auto* p : inPtr_) std::memset(p, 0, cfg_.period * sizeof(float));
            haveStagingIn = false;
        }

        if (!lostNow) {
            const auto t0 = clk::now();

            // Шаг 2. Обработка RT-кусками по cfg_.period. При совпадении
            // периодов (прямой hw-доступ) это ровно один вызов без копий.
            const unsigned rt = cfg_.period;
            const unsigned nChunks = haveStagingIn
                ? static_cast<unsigned>((period_ + rt - 1) / rt) : 1u;

            for (unsigned c = 0; c < nChunks; ++c) {
                if (haveStagingIn) {
                    const size_t off = static_cast<size_t>(c) * rt;
                    const size_t n = std::min<size_t>(rt, period_ - off);
                    for (unsigned ch = 0; ch < inCh_; ++ch)
                        std::memcpy(inPtr_[ch], inStagePtr_[ch] + off, n * sizeof(float));
                    for (unsigned ch = 0; ch < inCh_; ++ch)
                        if (n < rt) std::memset(inPtr_[ch] + n, 0, (rt - n) * sizeof(float));
                    for (auto* p : outPtr_) std::memset(p, 0, rt * sizeof(float));
                }
                if (callback_) {
                    callback_(inPtr_.data(), static_cast<int>(inCh_), outPtr_.data(),
                              static_cast<int>(outCh_), static_cast<int>(rt));
                }
                if (haveStagingIn) {
                    const size_t off = static_cast<size_t>(c) * rt;
                    const size_t n = std::min<size_t>(rt, period_ - off);
                    for (unsigned ch = 0; ch < outCh_; ++ch)
                        std::memcpy(outStagePtr_[ch] + off, outPtr_[ch], n * sizeof(float));
                }
            }
            const auto t1 = clk::now();
            const auto us = std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count();

            // Шаг 3. Запись.
            //  mmap: наш буфер → areas, commit (zero-copy).
            //  RW:   блокирующий writen.
            if (play_ && outMmap_) {
                const snd_pcm_uframes_t want = static_cast<snd_pcm_uframes_t>(rt);
                const snd_pcm_sframes_t put = mmapWrite(play_, outPtr_.data(), outCh_, want);
                if (put < 0) {
                    const int e = static_cast<int>(put);
                    if (isFatalDeviceError(e) || recoverDevice(e) < 0) lostNow = true;
                    else stats_.xruns++;
                }
            } else if (play_) {
                auto* src = (haveStagingIn ? outStagePtr_ : outPtr_).data();
                const snd_pcm_uframes_t want = haveStagingIn ? period_
                                                             : static_cast<snd_pcm_uframes_t>(rt);
                const snd_pcm_sframes_t err =
                    snd_pcm_writen(play_, reinterpret_cast<void**>(src), want);
                if (err < 0) {
                    const int e = static_cast<int>(err);
                    if (isFatalDeviceError(e) || recoverDevice(e) < 0) {
                        lostNow = true;
                    } else {
                        stats_.xruns++;
                    }
                } else if (err < static_cast<snd_pcm_sframes_t>(want)) {
                    stats_.xruns++;   // частичная запись = реальный недобор
                }
            }

            // Статистика — только время DSP (t0..t1).
            stats_.blocks++;
            if (static_cast<uint64_t>(us) > stats_.maxProcUs)
                stats_.maxProcUs = static_cast<uint64_t>(us);
            stats_.avgProcUs = stats_.avgProcUs * 0.995 + static_cast<double>(us) * 0.005;
            const double budget = 1.0e6 * static_cast<double>(cfg_.period) /
                                  static_cast<double>(cfg_.rate);
            stats_.dspLoadPct = 100.0 * stats_.avgProcUs / std::max(1.0, budget);
        }

        if (lostNow) markLost();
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
