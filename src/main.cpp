// MIX.G — точка входа. Headless: движок + HTTP API. UI отдаётся из ./web.
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 goodeeny <goodeeny@ya.ru>
#include "transport/TransportConfig.h"
#include "control/Session.h"
#include "control/RtCpus.h"
#include "control/RtTune.h"
#include "net/Api.h"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

// mlockall — до инициализации PipeWire/аллокаторов, чтобы уже поднятые
// страницы не выгружались планировщиком во время RT-цикла.
#include <sys/mman.h>

namespace {
void tryLockMemory() {
    if (mlockall(MCL_CURRENT | MCL_FUTURE) != 0) {
        std::fprintf(stderr,
                     "MIX.G: mlockall failed — RT memory not locked "
                     "(нужен CAP_IPC_LOCK или ulimit -l unlimited)\n");
    }
}
} // namespace

static mixg::Session* g_session = nullptr;

static void onSignal(int) {
    if (g_session) g_session->stopEngine();
    std::_Exit(0);
}

int main(int argc, char** argv) {
    std::string inDev  = "default";
    std::string outDev = "default";
    int    port   = 8080;
    int    period = 64;
    int    inCh   = 0;   // 0 = автоматически по устройству
    int    outCh  = 0;   // 0 = автоматически по устройству
    int    periods = 0;           // 0 = дефолт транспорта (3)
    int    rtPrio  = -1;          // -1 = дефолт (80); 0 = без SCHED_FIFO
    std::string rtCpus, irqCpus;  // списки ядер "2,3" (пусто — не трогать)
    std::string transport =
#ifdef MIXG_HAVE_PIPEWIRE
        "pipewire";
#else
        "alsa";
#endif
    std::string bind = "0.0.0.0";
    bool   startNow = true;
    bool   rtTune  = true;    // применять RT-тюнинг стенда при запуске (--no-rt-tune — выкл.)

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&](const char* def) -> std::string { return (i + 1 < argc) ? argv[++i] : def; };
        if      (a == "--in")     inDev  = next("default");
        else if (a == "--out")    outDev = next("default");
        else if (a == "--port")   port   = std::stoi(next("8080"));
        else if (a == "--bind")   bind   = next("0.0.0.0");
        else if (a == "--period") period = std::stoi(next("64"));
        else if (a == "--in-ch") inCh   = std::stoi(next("0"));
        else if (a == "--out-ch") outCh = std::stoi(next("0"));
        else if (a == "--periods") periods = std::stoi(next("3"));
        else if (a == "--rt-prio") rtPrio = std::stoi(next("80"));
        else if (a == "--transport") transport = next("pipewire");
        else if (a == "--rt-cpus") rtCpus = next("");
        else if (a == "--irq-cpus") irqCpus = next("");
        else if (a == "--no-start") startNow = false;
        else if (a == "--no-rt-tune") rtTune = false;
        else if (a == "--rt-tune") rtTune = true;
        else if (a == "--help" || a == "-h") {
            std::printf("MIX.G — headless live mixer\n"
                        "  --in <pcm>     ALSA capture device (default: default)\n"
                        "  --out <pcm>    ALSA playback device (default: default)\n"
                        "  --period <n>   frames per block (default: 64)\n"
                        "  --in-ch <n>    input channels (0 = auto from device)\n"
                        "  --out-ch <n>   output channels (0 = auto from device)\n"
                        "  --periods <n>  buffer periods (default: 3)\n"
                        "  --rt-prio <n>  SCHED_FIFO priority, 0 = off (default: 80)\n"
                        "  --transport <t> audio transport: pipewire|alsa (default: pipewire)\n"
                        "  --rt-cpus <l>  pin RT thread to CPUs (ALSA only), e.g. 2,3\n"
                        "  --irq-cpus <l> pin ALSA streams to CPUs, e.g. 2,3\n"
                        "  --bind <addr>  HTTP bind address (default: 0.0.0.0)\n"
                        "  --port <n>     HTTP port (default: 8080)\n"
                        "  --no-start     open HTTP only, engine from API\n"
                        "  --no-rt-tune   do not apply RT tuning at startup (default: apply if root)\n");
            return 0;
        }
    }

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);

    // RT-тюнинг стенда при запуске: governor=performance, C-states off,
    // IRQ USB-аудио на RT-ядра, rt_runtime=-1, watchdog=0, cpu_dma_latency=0.
    // Нужен root; без прав — тихо пропускаем (кроме подсказки в stderr).
    // MIXG_NO_RT_TUNE=1 или --no-rt-tune отключает.
    if (rtTune) {
        const char* env = std::getenv("MIXG_NO_RT_TUNE");
        if (!env || !*env || std::strcmp(env, "0") == 0) {
            mixg::RtTuneResult tr = mixg::applyRtTune(/*silent=*/false);
            if (tr.needRoot)
                std::fprintf(stderr, "MIX.G: RT tuning skipped (not root); for 0 xrun run: sudo sh tools/rt_tune.sh\n");
        }
    }

    // RT-память: до первого pw_init/Session — успеть разлочить всё, что
    // успело аллоцироваться, и запретить будущие page faults.
    tryLockMemory();

    mixg::Session session;
    g_session = &session;

    mixg::Api api(session);
    std::string err;
    if (!api.start(bind, port, err)) {
        std::fprintf(stderr, "MIX.G: cannot start HTTP on %s:%d\n", bind.c_str(), port);
        return 1;
    }
    std::printf("MIX.G: http://%s:%d/\n", bind.c_str(), port);

    if (startNow) {
        mixg::TransportConfig cfg;
        cfg.transport = transport;
        cfg.pcmIn  = inDev;
        cfg.pcmOut = outDev;
        cfg.period = static_cast<unsigned>(period);
        cfg.rate   = 48000;
        cfg.inCh   = inCh;
        cfg.outCh  = outCh;
        if (periods > 0) cfg.periods = static_cast<unsigned>(periods);
        if (rtPrio >= 0) { cfg.rtPrio = rtPrio > 0; cfg.rtNice = rtPrio; }
        // Ядра RT не заданы явно — берём isolcpus из /proc/cmdline.
        // RT на изолированных ядрах = ноль xrun (иначе делят их с IRQ).
        if (rtCpus.empty()) {
            cfg.rtCpus = mixg::detectIsolatedCpus();
            if (!cfg.rtCpus.empty())
                std::fprintf(stderr, "MIX.G: RT pinned to isolcpus %s\n", cfg.rtCpus.c_str());
        } else {
            cfg.rtCpus = rtCpus;
        }
        (void)irqCpus;

        if (!session.openDevice(cfg, err)) {
            // Устройство недоступно — это норма для живого пульта (USB выдернули).
            // Движок всё равно стартует и сам подхватит его, когда появится.
            std::fprintf(stderr, "MIX.G: %s\n", err.c_str());
            std::fprintf(stderr, "MIX.G: waiting for device; UI/API available\n");
            session.startEngine();
        } else {
            session.startEngine();
            std::printf("MIX.G: engine running (%s -> %s, period %d)\n",
                        inDev.c_str(), outDev.c_str(), period);
        }
    }

    // Ctrl-поток живёт всегда: пересобирает план по мере изменений модели.
    session.startControlLoop();

    // Главный поток ждёт SIGINT/SIGTERM.
    for (;;) std::this_thread::sleep_for(std::chrono::seconds(1));
    return 0;
}
