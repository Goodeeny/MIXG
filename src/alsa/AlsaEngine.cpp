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

// Формат на проводе по имени из конфига.
snd_pcm_format_t wireFormatFor(const std::string& s) {
    if (s == "float" || s == "f32" || s == "FLOAT") return SND_PCM_FORMAT_FLOAT_LE;
    if (s == "s16"   || s == "i16" || s == "S16")   return SND_PCM_FORMAT_S16_LE;
    return SND_PCM_FORMAT_S32_LE;
}

bool isS32(snd_pcm_format_t f) { return f == SND_PCM_FORMAT_S32_LE; }
bool isS16(snd_pcm_format_t f) { return f == SND_PCM_FORMAT_S16_LE; }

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
                                bool& convertOut, bool& interleavedOut,
                                snd_pcm_format_t& wireOut, bool& mmapAccessOut) -> bool {
        snd_pcm_format_t wf = SND_PCM_FORMAT_UNKNOWN;
        if (openStream(pcm, name, rate, playback, chOut, perOut, convertOut, interleavedOut,
                       wf, mmapAccessOut)) { wireOut = wf; return true; }
        const std::string plug = plugNameFor(name);
        if (plug.empty()) return false;
        // Важно: plughw — это уже конвертирующий слой, режим direct для него
        // неприменим (именно он требовал ровно FLOAT+NI и отклонял открытие).
        const bool savedDirect = cfg_.direct;
        cfg_.direct = false;
        wf = SND_PCM_FORMAT_UNKNOWN;
        const bool ok = openStream(pcm, plug, rate, playback, chOut, perOut, convertOut,
                                   interleavedOut, wf, mmapAccessOut);
        cfg_.direct = savedDirect;
        if (ok) {
            wireOut = wf;
            // Статус должен показывать реально открытое устройство.
            if (playback) cfg_.pcmOut = plug; else cfg_.pcmIn = plug;
        }
        return ok;
    };

    bool tmpMmap = false;
    (void)tmpMmap;
    if (!openWithFallback(play_, cfg_.pcmOut, /*playback=*/true, outCh_, per, outConvert_,
                          outInterleaved_, outWire_, outMmapAccess_)) {
        closePcm();
        return false;
    }
    outMmap_ = !outInterleaved_ && outMmapAccess_;
    period_ = per;
    // Период теперь запрошен точно (dir = 0), но карта вправе изменить его,
    // если запрошенное недостижимо. RT-цикл обязан работать ФАКТИЧЕСКИМ
    // периодом устройства — иначе каждый блок теряет/дублирует кадры и
    // накапливается дрейф.
    cfg_.period = static_cast<unsigned>(per);

    if (cfg_.capture && !cfg_.pcmIn.empty()) {
        snd_pcm_uframes_t cper = 0;
        // Вход опционален: без него микшер работает как воспроизводящий.
        if (!openWithFallback(capt_, cfg_.pcmIn, /*playback=*/false, inCh_, cper, inConvert_,
                              inInterleaved_, inWire_, inMmapAccess_)) {
            capt_ = nullptr;
            inCh_ = 0;
        }
        inMmap_ = capt_ && !inInterleaved_ && inMmapAccess_;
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
                            bool& convertFrames, bool& interleaved, snd_pcm_format_t& wireFmt,
                            bool& mmapAccess) {
    const auto stream = playback ? SND_PCM_STREAM_PLAYBACK : SND_PCM_STREAM_CAPTURE;
    const snd_pcm_format_t wantFmt = wireFormatFor(cfg_.sampleFormat);
    convertFrames = false;
    interleaved = false;
    mmapAccess = false;
    wireFmt = wantFmt;

    snd_pcm_hw_params_t* hwp = nullptr;
    snd_pcm_hw_params_alloca(&hwp);

    // Прямой путь (hw:) — только обязательные форматы; plug-путь — любые.
    const bool isHw = name.rfind("hw:", 0) == 0;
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

    if (snd_pcm_hw_params_any(pcm, hwp) < 0) return fail();

    // 1) Интерлив (S32/S16): XR18 умеет только его. mmap — zero-copy, rw — запасной.
    // 2) Если не вышло — non-interleaved (запрос «float/NI» для карт, что умеют).
    auto tryAccess = [&](snd_pcm_access_t a) {
        if (snd_pcm_hw_params_any(pcm, hwp) < 0) return false;
        return snd_pcm_hw_params_set_access(pcm, hwp, a) == 0;
    };
    bool okAccess = false;
    if (tryAccess(SND_PCM_ACCESS_MMAP_INTERLEAVED)) { interleaved = true; mmapAccess = true; okAccess = true; }
    else if (tryAccess(SND_PCM_ACCESS_RW_INTERLEAVED)) { interleaved = true; mmapAccess = false; okAccess = true; }
    else if (tryAccess(SND_PCM_ACCESS_MMAP_NONINTERLEAVED)) { interleaved = false; mmapAccess = true; okAccess = true; }
    else if (tryAccess(SND_PCM_ACCESS_RW_NONINTERLEAVED)) { interleaved = false; mmapAccess = false; okAccess = true; }
    if (!okAccess) return fail();

    if (snd_pcm_hw_params_set_format(pcm, hwp, wantFmt) < 0) {
        // Не берёт запрошенный формат — для plug-пути пробуем FLOAT (plug сконвертирует).
        if (!isHw && snd_pcm_hw_params_set_format(pcm, hwp, SND_PCM_FORMAT_FLOAT_LE) == 0) {
            wireFmt = SND_PCM_FORMAT_FLOAT_LE;
        } else if (isHw) {
            return fail();   // прямой путь обманывать не будем: пусть вызывающий выберет plug
        } else {
            return fail();
        }
    }

    unsigned nch = static_cast<unsigned>(playback ? cfg_.outCh : cfg_.inCh);
    snd_pcm_hw_params_set_channels_near(pcm, hwp, &nch);
    unsigned r = rate;
    snd_pcm_hw_params_set_rate_near(pcm, hwp, &r, nullptr);

    snd_pcm_uframes_t per = cfg_.period;
    // dir = 0 — «как есть», НЕ округлять.
    // Было dir = 1 («вверх»), и XR18 отдавала 64 → 65, 96 → 97.
    // Движок же обязан обрабатывать ровно N кадров на блок, поэтому
    // «лишний кадр» неоткуда взять — он превращался в дрейф и глитч.
    int dir = 0;
    snd_pcm_hw_params_set_period_size_near(pcm, hwp, &per, &dir);
    unsigned nper = cfg_.periods;
    snd_pcm_hw_params_set_periods_near(pcm, hwp, &nper, nullptr);

    if (snd_pcm_hw_params(pcm, hwp) < 0) return fail();

    // Фактические параметры могут отличаться от запрошенных — от них зависит
    // размер буферов и шаг чтения/записи.
    unsigned actualCh = 0, actualRate = 0;
    snd_pcm_hw_params_get_channels(hwp, &actualCh);
    snd_pcm_hw_params_get_rate(hwp, &actualRate, nullptr);
    snd_pcm_hw_params_get_period_size(hwp, &period, nullptr);

    // Проверяем, с каким форматом/доступом устройство реально открылось.
    snd_pcm_format_t actualFormat = SND_PCM_FORMAT_UNKNOWN;
    snd_pcm_access_t actualAccess = SND_PCM_ACCESS_RW_INTERLEAVED;
    snd_pcm_hw_params_get_format(hwp, &actualFormat);
    snd_pcm_hw_params_get_access(hwp, &actualAccess);
    const bool accInt = actualAccess == SND_PCM_ACCESS_MMAP_INTERLEAVED ||
                        actualAccess == SND_PCM_ACCESS_RW_INTERLEAVED;
    const bool accNonInt = actualAccess == SND_PCM_ACCESS_MMAP_NONINTERLEAVED ||
                           actualAccess == SND_PCM_ACCESS_RW_NONINTERLEAVED;
    const bool accMmap = actualAccess == SND_PCM_ACCESS_MMAP_INTERLEAVED ||
                         actualAccess == SND_PCM_ACCESS_MMAP_NONINTERLEAVED;

    // Прямой путь требует ровно того формата/доступа, что мы задумали.
    const bool intFmtOK = !isS32(actualFormat) && !isS16(actualFormat) &&
                          actualFormat != SND_PCM_FORMAT_FLOAT_LE;
    if (isHw) {
        if (accInt) { if (actualFormat != wantFmt) return fail(); }
        else if (accNonInt) { if (actualFormat != SND_PCM_FORMAT_FLOAT_LE) return fail(); }
        else return fail();
    } else {
        // plug-слой: что отдал — то отдал, лишь бы интерлив/NI поддерживался.
        if ((!accInt && !accNonInt) || intFmtOK) return fail();
    }
    interleaved = accInt;
    mmapAccess = accMmap;
    wireFmt = actualFormat;
    convertFrames = !accMmap;   // staging нужен только для RW-доступа (без mmap)

    if (actualCh == 0 || actualCh > 256 || period == 0 || period > kMaxDevicePeriod) {
        return fail();
    }
    if (actualRate && actualRate != rate) {
        // Отказываемся молча ресемплировать на RT-потоке: libasound не умеет
        // качественно и дёшево, а задержка станет неопределимой.
        return fail();
    }

    ch = actualCh;

    snd_pcm_sw_params_t* swp = nullptr;
    snd_pcm_sw_params_alloca(&swp);
    snd_pcm_sw_params_current(pcm, swp);
    // Для mmap буфер уже готов; start_threshold = период — минимум задержки.
    snd_pcm_sw_params_set_start_threshold(pcm, swp,
        playback ? (mmapAccess ? period : static_cast<snd_pcm_uframes_t>(period * nper)) : 1);
    snd_pcm_sw_params_set_avail_min(pcm, swp, period);
    snd_pcm_sw_params(pcm, swp);
    snd_pcm_prepare(pcm);
    std::fprintf(stderr, "mixg: %s %s %s %uch period %lu\n",
                 playback ? "out" : "in", name.c_str(),
                 interleaved ? (mmapAccess ? "mmap-int" : "rw-int") :
                               (mmapAccess ? "mmap-ni" : "rw-ni"),
                 actualCh, static_cast<unsigned long>(period));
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
    static thread_local int waitedMs = 0;
    for (;;) {
        const int rc = snd_pcm_wait(pcm, 250);
        if (rc < 0) return static_cast<snd_pcm_sframes_t>(rc);
        const snd_pcm_state_t s = snd_pcm_state(pcm);
        if (s == SND_PCM_STATE_DISCONNECTED) return -ENODEV;
        if (s == SND_PCM_STATE_XRUN || s == SND_PCM_STATE_SUSPENDED ||
            s == SND_PCM_STATE_SETUP)
            return -EPIPE;
        if (rc > 0) { waitedMs = 0; return rc; }
        waitedMs += 250;
        if (waitedMs >= 1500) { waitedMs = 0; return -ENODEV; }
    }
}

snd_pcm_sframes_t AlsaEngine::mmapRead(snd_pcm_t* pcm, float* const* dst, unsigned ch,
                                       snd_pcm_uframes_t n) {
    (void)ch;
    // Модель №2 (JACK2): ожидание — ОДНО, на выходе, в начале цикла.
    // Здесь читаем без своего wait: вход тикает тем же периодом.
    return snd_pcm_mmap_readn(pcm, reinterpret_cast<void**>(const_cast<float**>(dst)), n);
}

snd_pcm_sframes_t AlsaEngine::mmapWrite(snd_pcm_t* pcm, float* const* src, unsigned ch,
                                        snd_pcm_uframes_t n) {
    (void)ch;
    return snd_pcm_mmap_writen(pcm, reinterpret_cast<void**>(const_cast<float**>(src)), n);
}

snd_pcm_sframes_t AlsaEngine::waitAndCheckI(snd_pcm_t* pcm) {
    // Единая точка ожидания цикла (модель №2): ждём событие на ВЫХОДЕ
    // (драйвер такта). Вход читается тем же периодом — у XR18 in/out
    // идут от одного USB-клока (drift=0, подтверждено bench'ем).
    //
    // ВАЖНО: ждём с КОНЕЧНЫМ таймаутом (250 мс), а не −1. На отключённом
    // USB-устройстве драйвер может вообще не разбудить snd_pcm_wait (события
    // не приходят), и RT-поток залипал навсегда — «движок повис», а stop()
    // (ждёт running_=false) и HTTP /api/engine/stop висели вместе с ним.
    // При таймауте проверяем состояние: DISCONNECTED → -ENODEV (уходим в
    // LOST → tryReopen), XRUN/SUSPENDED/SETUP → -EPIPE (recover). Если же
    // стрим по-прежнему RUNNING и событий нет слишком долго (1.5 с) —
    // считаем устройство пропавшим.
    static thread_local int waitedMs = 0;
    for (;;) {
        const int rc = snd_pcm_wait(pcm, 250);
        if (rc < 0) return static_cast<snd_pcm_sframes_t>(rc);
        const snd_pcm_state_t s = snd_pcm_state(pcm);
        if (s == SND_PCM_STATE_DISCONNECTED) return -ENODEV;
        if (s == SND_PCM_STATE_XRUN || s == SND_PCM_STATE_SUSPENDED ||
            s == SND_PCM_STATE_SETUP)
            return -EPIPE;
        if (rc > 0) { waitedMs = 0; return rc; }
        // rc == 0: таймаут без события. Продолжаем ждать, пока не истечёт
        // «терпение» (1.5 с) — тогда устройство считаем потерянным.
        waitedMs += 250;
        if (waitedMs >= 1500) { waitedMs = 0; return -ENODEV; }
    }
}

// интерлив на проводе (S32/S16/FLOAT) — конвертация в памяти.
// wire → float ⊕: каждый канал из interleaved-буфера в его нить inPtr_[c].
void AlsaEngine::wireToFloatIn(snd_pcm_uframes_t n) {
    const unsigned ch = inCh_;
    const snd_pcm_format_t f = inWire_;
    if (isS32(f)) {
        const int32_t* w = reinterpret_cast<const int32_t*>(inWireBuf_.data());
        constexpr float k = 1.0f / 2147483648.0f;
        for (unsigned c = 0; c < ch; ++c) {
            float* d = inPtr_[c];
            for (snd_pcm_uframes_t i = 0; i < n; ++i) d[i] = w[i * ch + c] * k;
        }
    } else if (isS16(f)) {
        const int16_t* w = reinterpret_cast<const int16_t*>(inWireBuf_.data());
        constexpr float k = 1.0f / 32768.0f;
        for (unsigned c = 0; c < ch; ++c) {
            float* d = inPtr_[c];
            for (snd_pcm_uframes_t i = 0; i < n; ++i) d[i] = w[i * ch + c] * k;
        }
    } else {   // FLOAT
        const float* w = reinterpret_cast<const float*>(inWireBuf_.data());
        for (unsigned c = 0; c < ch; ++c) {
            float* d = inPtr_[c];
            for (snd_pcm_uframes_t i = 0; i < n; ++i) d[i] = w[i * ch + c];
        }
    }
}

// float → wire ⊕ (с клипом для целых форматов).
void AlsaEngine::floatToWireOut(snd_pcm_uframes_t n) {
    const unsigned ch = outCh_;
    const snd_pcm_format_t f = outWire_;
    if (isS32(f)) {
        int32_t* w = reinterpret_cast<int32_t*>(outWireBuf_.data());
        for (unsigned c = 0; c < ch; ++c) {
            const float* s = outPtr_[c];
            for (snd_pcm_uframes_t i = 0; i < n; ++i) {
                float v = s[i];
                v = v > 1.0f ? 1.0f : (v < -1.0f ? -1.0f : v);
                w[i * ch + c] = static_cast<int32_t>(v * 2147483647.0f);
            }
        }
    } else if (isS16(f)) {
        int16_t* w = reinterpret_cast<int16_t*>(outWireBuf_.data());
        for (unsigned c = 0; c < ch; ++c) {
            const float* s = outPtr_[c];
            for (snd_pcm_uframes_t i = 0; i < n; ++i) {
                float v = s[i];
                v = v > 1.0f ? 1.0f : (v < -1.0f ? -1.0f : v);
                w[i * ch + c] = static_cast<int16_t>(v * 32767.0f);
            }
        }
    } else {   // FLOAT
        float* w = reinterpret_cast<float*>(outWireBuf_.data());
        for (unsigned c = 0; c < ch; ++c) {
            const float* s = outPtr_[c];
            for (snd_pcm_uframes_t i = 0; i < n; ++i) w[i * ch + c] = s[i];
        }
    }
}

snd_pcm_sframes_t AlsaEngine::readInterleaved(snd_pcm_t* pcm, snd_pcm_uframes_t n) {
    // БЛОКИРУЮЩЕЕ чтение ровно n кадров (как в bench): это ОДНО ожидание цикла,
    // оно ждёт именно готовность ВХОДА. avail_update-вариант давал недобор
    // (вход пуст сразу после wait на выходе) — сигнал пропадал.
    // Второго ожидания нет: write ниже не ждёт (к этому моменту выход готов).
    if (inMmapAccess_)
        return snd_pcm_mmap_readi(pcm, inWireBuf_.data(), n);
    return snd_pcm_readi(pcm, inWireBuf_.data(), n);
}

snd_pcm_sframes_t AlsaEngine::writeInterleaved(snd_pcm_t* pcm, snd_pcm_uframes_t n) {
    // НЕБЛОКИРУЮЩАЯ запись: пишем столько, сколько помещается по avail.
    // Блокирующий write при полном буфере тормозил цикл → вход переполнялся
    // (capture overrun → тихий пропуск блока). При равном темпе in/out
    // avail ≈ period, терять нечего; при недоборе остаток — тишина.
    const snd_pcm_sframes_t av = snd_pcm_avail_update(pcm);
    if (av < 0) return av;
    const snd_pcm_uframes_t put =
        static_cast<snd_pcm_uframes_t>(av) < n ? static_cast<snd_pcm_uframes_t>(av) : n;
    if (put == 0) return 0;
    if (outMmapAccess_)
        return snd_pcm_mmap_writei(pcm, outWireBuf_.data(), put);
    return snd_pcm_writei(pcm, outWireBuf_.data(), put);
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

    // Буферы провода — только для interleaved-устройств (XR18 S32).
    {
        const size_t frames = static_cast<size_t>(std::max(inPeriod_, period_));
        const size_t fsz = (inWire_ == SND_PCM_FORMAT_S16_LE || outWire_ == SND_PCM_FORMAT_S16_LE)
                               ? 2 : 4;
        if (inInterleaved_ && inCh_)
            inWireBuf_.assign(static_cast<size_t>(inCh_) * frames * fsz, 0);
        if (outInterleaved_ && outCh_)
            outWireBuf_.assign(static_cast<size_t>(outCh_) * frames * fsz, 0);
    }
}

void AlsaEngine::closePcm() {
    // drop перед close: на отключённом USB-устройстве снимает активный
    // стрим-хэндл и ускоряет закрытие (иначе close может ждать драйвер).
    if (capt_) { snd_pcm_drop(capt_); snd_pcm_close(capt_); capt_ = nullptr; }
    if (play_) { snd_pcm_drop(play_); snd_pcm_close(play_); play_ = nullptr; }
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
    // Ждём выход RT-потока не дольше 2.5 с (он может лечь на 250-мс wait +
    // close мёртвого USB-хэндла). Дольше — не блокируем HTTP-поток навсегда:
    // хэндлы уже закрыл/закроет tryReopen/closePcm; поток завершится сам.
    for (int i = 0; i < 250 && running_.load(std::memory_order_acquire); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
}

int AlsaEngine::recoverDevice(int err) {
    // -EPIPE: xrun, -ESTRPIPE: suspend, -EBADFD: неверное состояние.
    // Всё это лечится prepare/resume.
    //
    // ПОДВОДНЫЙ КАМЕНЬ XR18: если закончился ТОЛЬКО playback (underrun), а
    // capture всё ещё RUNNING, то snd_pcm_prepare(play) на этой карте
    // возвращает EBUSY («Device or resource busy») — и звук остаётся мёртвым
    // навсегда (звук 1 с → тишина). Поэтому:
    //   1) сначала DROP обоих потоков (переводит RUNNING → SETUP), после чего
    //      prepare уже не конфликтует;
    //   2) prepare обоих;
    //   3) capture надо стартовать явно (PREPARED сам не просыпается).
    const bool known = (err == -EPIPE || err == -ESTRPIPE || err == -EBADFD);
    if (!known) return 1;      // не наша ошибка — сигнал «не смогли»

    // Устройство выдернуто (USB): drop/prepare/start на DISCONNECTED-хэндле
    // в ALSA могут блокироваться — сразу отдаём «потеряно», без них.
    if ((play_ && snd_pcm_state(play_) == SND_PCM_STATE_DISCONNECTED) ||
        (capt_ && snd_pcm_state(capt_) == SND_PCM_STATE_DISCONNECTED))
        return -1;

    // Шаг 1: drop обоих — освобождает активный стрим-хэндл от блокировки.
    if (play_) { snd_pcm_drop(play_); }
    if (capt_) { snd_pcm_drop(capt_); }
    // Drop переводит в SETUP, но капли задержки на USB-стекле XR18 ещё нужны,
    // чтобы ядро отпустило ресурс до prepare.
    std::this_thread::sleep_for(std::chrono::microseconds(500));

    auto fix = [](snd_pcm_t* pcm) -> bool {
        if (!pcm) return true;
        if (snd_pcm_prepare(pcm) < 0) return false;
        return true;
    };

    bool ok = true;
    if (play_) ok = fix(play_) && ok;
    if (capt_) ok = fix(capt_) && ok;

    // Capture в PREPARED не проснётся сам — запускаем (playback стартует
    // на первом write). Без этого wait висит вечно.
    if (ok && capt_) {
        const int st = snd_pcm_state(capt_);
        if (st == SND_PCM_STATE_PREPARED) snd_pcm_start(capt_);
    }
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

    // Capture в состоянии PREPARED сам не «просыпается» — snd_pcm_wait на нём
    // висит вечно. Плейбэк стартует на первом write, а capture нужно запустить
    // явно. Без этого RT-поток блокируется в первом snd_pcm_wait и метрики = 0.
    if (capt_) {
        const int st = snd_pcm_state(capt_);
        if (st == SND_PCM_STATE_PREPARED) {
            snd_pcm_start(capt_);
        }
    }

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
        // stopEngine/closePcm мог закрыть хэндлы (stop() ограничен 2.5 с, а
        // поток мог ещё не выйти) — без guard'а читали бы nullptr/висящий pcm.
        if (!play_ && !capt_) {
            // Хэндлов нет: close()/stop() закрыли их (или reopen не удался) —
            // не крутимся в busy-loop до quit_. LOST-состояние вернёт хэндлы.
            if (deviceLost_.load(std::memory_order_relaxed)) {
                const auto now = clk::now();
                if (now - lastReopen >= std::chrono::seconds(1)) { lastReopen = now; tryReopen(); }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }
        bool lostNow = false;
        // Точка пробуждения — до единого wait. Нужна для честного замера
        // полного блокирующего времени (wake→write), а не только DSP.
        const auto tRead0 = clk::now();

        // Одно ожидание: ждём ВХОД (capture) — источник данных такта.
        // Выход пишется без ожидания (буфер выхода). На XR18 in/out — один
        // USB-клок, период совпадает; ждать выход раньше входа — двойное ожидание.
        snd_pcm_t* waitOn = capt_ ? capt_ : play_;
        int64_t waitedUs = 0;
        if (waitOn) {
            const auto tWait0 = clk::now();
            const snd_pcm_sframes_t wr = waitAndCheckI(waitOn);
            waitedUs = std::chrono::duration_cast<std::chrono::microseconds>(
                           clk::now() - tWait0).count();
            if (wr < 0) {
                const int e = static_cast<int>(wr);
                if (isFatalDeviceError(e) || recoverDevice(e) < 0) lostNow = true;
            }
        }

        // Шаг 1. Чтение — ровно периодом устройства.
        // Периоды входа и выхода должны совпадать (XR18 при dir=0 даёт
        // одинаковые 64/96). Если не совпали — openPcm() уже предупредил;
        // здесь просто используем период ВХОДА, чтобы читать ровно столько,
        // сколько нужно стриму.
        const unsigned inPer = inPeriod_ ? static_cast<unsigned>(inPeriod_)
                                         : cfg_.period;
        bool haveStagingIn = false;   // staging не нужен при равных периодах

        if (lostNow) {
            // Драйвер упал на wait — не читаем, уйдём в markLost().
        } else if (capt_ && inInterleaved_) {
            const snd_pcm_uframes_t want = static_cast<snd_pcm_uframes_t>(inPer);
            const snd_pcm_sframes_t got = readInterleaved(capt_, want);
            if (got < 0) {
                const int e = static_cast<int>(got);
                if (isFatalDeviceError(e) || recoverDevice(e) < 0) lostNow = true;
                else { stats_.xruns++; for (auto* p : inPtr_) std::memset(p, 0, cfg_.period * sizeof(float)); }
            } else if (got < static_cast<snd_pcm_sframes_t>(want)) {
                wireToFloatIn(static_cast<snd_pcm_uframes_t>(got));
                for (unsigned c = 0; c < inCh_; ++c)
                    std::memset(inPtr_[c] + got, 0, static_cast<size_t>(want - got) * sizeof(float));
            } else {
                wireToFloatIn(want);
            }
        } else if (capt_ && inMmap_) {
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
            if (play_ && outInterleaved_) {
                const snd_pcm_uframes_t want = static_cast<snd_pcm_uframes_t>(rt);
                floatToWireOut(want);
                const snd_pcm_sframes_t put = writeInterleaved(play_, want);
                if (put < 0) {
                    const int e = static_cast<int>(put);
                    const bool ours = isFatalDeviceError(e) || recoverDevice(e) < 0;
                    if (ours) lostNow = true;
                    else stats_.xruns++;
                }
            } else if (play_ && outMmap_) {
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

        // --- Пейсинг-предохранитель (анти busy-loop) — ТОЛЬКО для «не таймящих».
        // На реальной карте snd_pcm_wait спит почти весь период (waitedUs≈period).
        // У dummy/null wait возвращается мгновенно (waitedUs≈0) — тогда без
        // сна RT-поток SCHED_FIFO крутится в busy-loop и выжигает ядро.
        // ВАЖНО: на настоящей карте сон НЕ добавляем вообще (иначе лишний сон
        // в duplex-цикле рассинхронизирует in/out → XR18 уходит в XRUN и
        // recover «Device or resource busy»). Порог: ждали меньше 1/4 периода
        // = «не таймящий» драйвер.
        if (!lostNow) {
            const int64_t periodUs = static_cast<int64_t>(1e6 * cfg_.period / cfg_.rate);
            if (waitedUs < periodUs / 4) {
                const int64_t spentUs = std::chrono::duration_cast<std::chrono::microseconds>(
                    clk::now() - tRead0).count();
                const int64_t remainUs = periodUs - spentUs;
                if (remainUs > 0)
                    std::this_thread::sleep_for(std::chrono::microseconds(remainUs));
            }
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
