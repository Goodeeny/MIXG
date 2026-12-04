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

// Привязать текущий поток к ядрам из списка "2,3" (как isolcpus=2,3).
//
// Зачем: без привязки RT-поток мигрирует между ядрами (на 4-ядерном стенде
// без isolcpus — между всеми). USB-прерывание xhci при этом приходит на
// ЛЮБОЕ ядро, и wake-up RT-потока часто случается не на том ядре, где
// поток спал — это десятки µs джиттера. Пин на выделенные isolcpus-ядра
// убирает и миграции, и работу рядом с IRQ/ksoftirqd.
bool tryPinToCpus(const std::string& list) {
    if (list.empty()) return true;
    cpu_set_t set;
    CPU_ZERO(&set);
    int n = 0;
    size_t i = 0;
    while (i < list.size()) {
        while (i < list.size() && (list[i] == ',' || list[i] == ' ')) ++i;
        if (i >= list.size()) break;
        int cpu = 0;
        bool any = false;
        while (i < list.size() && list[i] >= '0' && list[i] <= '9') {
            cpu = cpu * 10 + (list[i] - '0');
            any = true;
            ++i;
        }
        if (!any) break;
        if (cpu >= 0 && cpu < CPU_SETSIZE) { CPU_SET(cpu, &set); ++n; }
    }
    if (n == 0) return true;
    const int rc = pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
    if (rc != 0) {
        std::fprintf(stderr, "mixg: pin RT thread to '%s' failed: %s\n",
                     list.c_str(), std::strerror(rc));
        return false;
    }
    std::fprintf(stderr, "mixg: RT thread pinned to CPU %s\n", list.c_str());
    return true;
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
    // Период теперь запрошен точно (dir = 0), но карта вправе изменить его,
    // если запрошенное недостижимо. RT-цикл обязан работать ФАКТИЧЕСКИМ
    // периодом устройства — иначе каждый блок теряет/дублирует кадры и
    // накапливается дрейф.
    cfg_.period = static_cast<unsigned>(per);

    if (cfg_.capture && !cfg_.pcmIn.empty()) {
        snd_pcm_uframes_t cper = 0;
        // Вход опционален: без него микшер работает как воспроизводящий.
        if (!openWithFallback(capt_, cfg_.pcmIn, /*playback=*/false, inCh_, cper, inConvert_)) {
            capt_ = nullptr;
            inCh_ = 0;
        }
        inPeriod_ = cper ? cper : period_;
        // Вход и выход должны иметь ОДИН период: иначе RT-такт не совпадает
        // с одним из стримов. Если карта не дала одинаковый — честно говорим
        // об этом, а не маскируем staging-слоем.
        if (inPeriod_ != period_) {
            std::fprintf(stderr,
                "mixg: ВНИМАНИЕ: период входа %lu != выхода %lu — возможен дрейф\n",
                static_cast<unsigned long>(inPeriod_),
                static_cast<unsigned long>(period_));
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
    // dir = 0 — «как есть», НЕ округлять.
    // Было dir = 1 («вверх»), и XR18 отдавала 64 → 65, 96 → 97.
    // Движок же обязан обрабатывать ровно N кадров на блок, поэтому
    // «лишний кадр» неоткуда взять — он превращался в дрейф и глитч.
    // Карта умеет точный период (проверено: 64 → 64, 96 → 96).
    int dir = 0;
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
// делают begin/commit над DMA-буфером. Перед вызовом — snd_pcm_wait.
//
// ВАЖНО: таймаут −1 (бесконечно). Раньше был 1000 ms, и когда USB-пакет
// запаздывал (или ядро ловило временный сон xHCI), snd_pcm_wait возвращался
// по ТАЙМАУТУ (0), затем mmap_readn отдавал −EPIPE — и строка xrun
// показывала «реальную потерю», которой на самом деле не было: данные
// догоняли через тот же период. В итоге статистика врала мс+.
//
// Теперь ждём события без таймаута, а если стрим действительно сломан
// (XRUN / SUSPENDED / SETUP), recoverDevice вызывается сразу — без
// дополнительного «сна» на секунду.
static snd_pcm_sframes_t waitAndCheck(snd_pcm_t* pcm) {
    for (;;) {
        const int rc = snd_pcm_wait(pcm, -1);
        if (rc < 0) return static_cast<snd_pcm_sframes_t>(rc);
        const snd_pcm_state_t s = snd_pcm_state(pcm);
        if (s == SND_PCM_STATE_XRUN || s == SND_PCM_STATE_SUSPENDED ||
            s == SND_PCM_STATE_SETUP || s == SND_PCM_STATE_DISCONNECTED)
            return s == SND_PCM_STATE_DISCONNECTED ? -ENODEV : -EPIPE;
        return rc;   // готово (или 0 — сигнал прерывания)
    }
}

snd_pcm_sframes_t AlsaEngine::mmapRead(snd_pcm_t* pcm, float* const* dst, unsigned ch,
                                       snd_pcm_uframes_t n) {
    (void)ch;
    const snd_pcm_sframes_t rc = waitAndCheck(pcm);
    if (rc < 0) return rc;
    return snd_pcm_mmap_readn(pcm, reinterpret_cast<void**>(const_cast<float**>(dst)), n);
}

snd_pcm_sframes_t AlsaEngine::mmapWrite(snd_pcm_t* pcm, float* const* src, unsigned ch,
                                        snd_pcm_uframes_t n) {
    (void)ch;
    const snd_pcm_sframes_t rc = waitAndCheck(pcm);
    if (rc < 0) return rc;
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

    // Промежуточный слой для устройств с периодом входа > RT-такта.
    // Вход и выход могут иметь РАЗНЫЕ фактические периоды (XR18: 66 vs 65),
    // поэтому размер staging берём по входу, а не по выходу.
    const size_t stageN = inPeriod_ > period_ ? static_cast<size_t>(inPeriod_)
                                              : static_cast<size_t>(period_);
    if (stageN > n) {
        inStaging_.assign(static_cast<size_t>(inCh_) * stageN, 0.0f);
        outStaging_.assign(static_cast<size_t>(outCh_) * stageN, 0.0f);
        inStagePtr_.resize(inCh_);
        outStagePtr_.resize(outCh_);
        for (unsigned c = 0; c < inCh_; ++c)
            inStagePtr_[c] = inStaging_.data() + static_cast<size_t>(c) * stageN;
        for (unsigned c = 0; c < outCh_; ++c)
            outStagePtr_[c] = outStaging_.data() + static_cast<size_t>(c) * stageN;
    }
}

void AlsaEngine::closePcm() {
    if (capt_) { snd_pcm_close(capt_); capt_ = nullptr; }
    if (play_) { snd_pcm_close(play_); play_ = nullptr; }
    inPeriod_ = 0;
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
        // Порядок важен: сначала affinity, затем SCHED_FIFO. Иначе уже
        // SCHED_FIFO-поток мог разбудиться на чужом ядре и выполнять
        // часть первого блока там.
        if (!cfg_.rtCpus.empty()) tryPinToCpus(cfg_.rtCpus);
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
        // Точка пробуждения — до snd_pcm_wait в чтении. Нужна для честного
        // замера полного блокирующего времени (wake→write), а не только DSP.
        const auto tRead0 = clk::now();

        // Шаг 1. Чтение — ровно периодом устройства.
        // Периоды входа и выхода должны совпадать (XR18 при dir=0 даёт
        // одинаковые 64/96). Если не совпали — openPcm() уже предупредил;
        // здесь просто используем период ВХОДА, чтобы читать ровно столько,
        // сколько нужно стриму.
        const unsigned inPer = inPeriod_ ? static_cast<unsigned>(inPeriod_)
                                         : cfg_.period;
        bool haveStagingIn = false;   // staging не нужен при равных периодах

        if (capt_ && inMmap_) {
            const snd_pcm_uframes_t want = static_cast<snd_pcm_uframes_t>(inPer);
            float* const* dst = inPtr_.data();
            const snd_pcm_sframes_t got = mmapRead(capt_, dst, inCh_, want);
            if (got < 0) {
                const int e = static_cast<int>(got);
                if (isFatalDeviceError(e) || recoverDevice(e) < 0) lostNow = true;
                else { stats_.xruns++; for (auto* p : inPtr_) std::memset(p, 0, cfg_.period * sizeof(float)); }
            } else if (got < static_cast<snd_pcm_sframes_t>(want)) {
                for (unsigned c = 0; c < inCh_; ++c)
                    std::memset(dst[c] + got, 0, static_cast<size_t>(want - got) * sizeof(float));
            }
        } else if (capt_) {
            auto* dst = inPtr_.data();
            const snd_pcm_sframes_t err = snd_pcm_readn(capt_, reinterpret_cast<void**>(dst), inPer);
            if (err < 0) {
                const int e = static_cast<int>(err);
                if (isFatalDeviceError(e) || recoverDevice(e) < 0) {
                    lostNow = true;
                } else {
                    stats_.xruns++;
                    for (auto* p : inPtr_) std::memset(p, 0, cfg_.period * sizeof(float));
                }
            } else if (err < static_cast<snd_pcm_sframes_t>(inPer)) {
                for (unsigned c = 0; c < inCh_; ++c)
                    std::memset(inPtr_[c] + err, 0, static_cast<size_t>(inPer - err) * sizeof(float));
            }
        } else {
            for (auto* p : inPtr_) std::memset(p, 0, cfg_.period * sizeof(float));
        }

        // Гистограмма интервала между стартами блоков: сколько блоков пришло
        // с задержкой > 2 периодов (реальный «пропуск» входа) и с большним
        // (> 20 мс — уже слышно как пауза в источнике). Без этого «xruns»
        // нельзя отличить от артефакта snd_pcm_wait().
        {
            static auto prevRead = tRead0;
            if (stats_.blocks > 0) {
                const auto dtUs = std::chrono::duration_cast<std::chrono::microseconds>(
                                      tRead0 - prevRead).count();
                const int64_t periodUs = static_cast<int64_t>(1e6 * cfg_.period / cfg_.rate);
                if (dtUs > 2 * periodUs)              stats_.late2x++;
                if (dtUs > 20 * periodUs)             stats_.late20x++;
                if (dtUs > static_cast<int64_t>(stats_.maxGapUs)) stats_.maxGapUs = dtUs;
            }
            prevRead = tRead0;
        }

        if (!lostNow) {
            const auto t0 = clk::now();

            // Шаг 2. Обработка ровно одним RT-тактом = периодом устройства.
            // Никаких staging-слоёв: вход и выход уже совпадают по периоду.
            const unsigned rt = cfg_.period;
            if (callback_) {
                callback_(inPtr_.data(), static_cast<int>(inCh_), outPtr_.data(),
                          static_cast<int>(outCh_), static_cast<int>(rt));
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
                    const bool ours = isFatalDeviceError(e) || recoverDevice(e) < 0;
                    if (ours) lostNow = true;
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

            // Полное время от пробуждения до конца записи.
            const auto tWrite = clk::now();
            const auto usWake = std::chrono::duration_cast<std::chrono::microseconds>(
                                    tWrite - tRead0).count();

            // Статистика — только время DSP (t0..t1).
            stats_.blocks++;
            if (static_cast<uint64_t>(us) > stats_.maxProcUs)
                stats_.maxProcUs = static_cast<uint64_t>(us);
            if (static_cast<uint64_t>(usWake) > stats_.maxWakeUs)
                stats_.maxWakeUs = static_cast<uint64_t>(usWake);
            stats_.avgProcUs = stats_.avgProcUs * 0.995 + static_cast<double>(us) * 0.005;
            stats_.avgWakeUs = stats_.avgWakeUs * 0.995 + static_cast<double>(usWake) * 0.005;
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
