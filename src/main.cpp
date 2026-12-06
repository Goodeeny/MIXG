// MIX.G — точка входа. Headless: движок + HTTP API. UI отдаётся из ./web.
#include "transport/TransportConfig.h"
#include "control/Session.h"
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

// Прочитать isolcpus= из /proc/cmdline и вернуть список как для --rt-cpus
// ("0,1"). Пусто — если isolcpus не задан. Диапазоны a-b разворачиваются.
std::string detectIsolatedCpus() {
    std::FILE* f = std::fopen("/proc/cmdline", "r");
    if (!f) return {};
    char buf[4096] = {0};
    std::size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
    std::fclose(f);
    buf[n] = '\0';
    std::string line(buf);
    const std::string key = "isolcpus=";
    std::size_t p = line.find(key);
    if (p == std::string::npos) return {};
    p += key.size();
    std::size_t e = line.find(' ', p);
    std::string spec = line.substr(p, e == std::string::npos ? e : e - p);
    // "0,1" или "0-3" или "0-1,3" → "0,1,..."
    std::string out;
    std::size_t i = 0;
    while (i < spec.size()) {
        std::size_t j = spec.find(',', i);
        if (j == std::string::npos) j = spec.size();
        std::string tok = spec.substr(i, j - i);
        i = j + 1;
        if (tok.empty()) continue;
        std::size_t dash = tok.find('-');
        auto append = [&](int c) {
            if (!out.empty()) out += ',';
            out += std::to_string(c);
        };
        if (dash == std::string::npos) {
            append(std::atoi(tok.c_str()));
        } else {
            int a = std::atoi(tok.substr(0, dash).c_str());
            int b = std::atoi(tok.substr(dash + 1).c_str());
            for (int c = a; c <= b; ++c) append(c);
        }
    }
    return out;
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
    int    inCh   = 2;
    int    outCh  = 2;
    int    periods = 0;           // 0 = дефолт транспорта (3)
    int    rtPrio  = -1;          // -1 = дефолт (80); 0 = без SCHED_FIFO
    std::string rtCpus, irqCpus;  // списки ядер "2,3" (пусто — не трогать)
    std::string transport = "pipewire";   // pipewire | alsa
    std::string bind = "0.0.0.0";
    bool   startNow = true;

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&](const char* def) -> std::string { return (i + 1 < argc) ? argv[++i] : def; };
        if      (a == "--in")     inDev  = next("default");
        else if (a == "--out")    outDev = next("default");
        else if (a == "--port")   port   = std::stoi(next("8080"));
        else if (a == "--bind")   bind   = next("0.0.0.0");
        else if (a == "--period") period = std::stoi(next("64"));
        else if (a == "--in-ch") inCh   = std::stoi(next("2"));
        else if (a == "--out-ch") outCh = std::stoi(next("2"));
        else if (a == "--periods") periods = std::stoi(next("3"));
        else if (a == "--rt-prio") rtPrio = std::stoi(next("80"));
        else if (a == "--transport") transport = next("pipewire");
        else if (a == "--rt-cpus") rtCpus = next("");
        else if (a == "--irq-cpus") irqCpus = next("");
        else if (a == "--no-start") startNow = false;
        else if (a == "--help" || a == "-h") {
            std::printf("MIX.G — headless live mixer\n"
                        "  --in <pcm>     ALSA capture device (default: default)\n"
                        "  --out <pcm>    ALSA playback device (default: default)\n"
                        "  --period <n>   frames per block (default: 64)\n"
                        "  --in-ch <n>    input channels (default: 2, e.g. 4 for 4x4)\n"
                        "  --out-ch <n>   output channels (default: 2)\n"
                        "  --periods <n>  buffer periods (default: 3)\n"
                        "  --rt-prio <n>  SCHED_FIFO priority, 0 = off (default: 80)\n"
                        "  --transport <t> audio transport: pipewire|alsa (default: pipewire)\n"
                        "  --rt-cpus <l>  pin RT thread to CPUs (ALSA only), e.g. 2,3\n"
                        "  --irq-cpus <l> pin ALSA streams to CPUs, e.g. 2,3\n"
                        "  --bind <addr>  HTTP bind address (default: 0.0.0.0)\n"
                        "  --port <n>     HTTP port (default: 8080)\n"
                        "  --no-start     open HTTP only, engine from API\n");
            return 0;
        }
    }

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);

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
            cfg.rtCpus = detectIsolatedCpus();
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
