// MIX.G — автоматическое применение RT-тюнинга стенда при запуске. См. RtTune.h.
#include "control/RtTune.h"
#include "control/RtCpus.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>

namespace mixg {
namespace {

bool writeFile(const std::string& path, const std::string& val) {
    std::ofstream f(path, std::ios::trunc);
    if (!f) return false;
    f << val;
    return static_cast<bool>(f);
}

std::string readFile(const std::string& path) {
    std::ifstream f(path);
    if (!f) return {};
    std::string s;
    std::getline(f, s);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    return s;
}

bool isRoot() { return ::geteuid() == 0; }

// Список всех CPU системы: "0,1,2,3".
std::string allCpus() {
    long n = ::sysconf(_SC_NPROCESSORS_ONLN);
    std::string out;
    for (long i = 0; i < n; ++i) {
        if (!out.empty()) out += ',';
        out += std::to_string(i);
    }
    return out;
}

// Развернуть "0,1" / "0-1" / "0-1,3" в вектор int.
std::vector<int> parseCpuList(const std::string& spec) {
    std::vector<int> out;
    std::size_t i = 0;
    while (i < spec.size()) {
        std::size_t j = spec.find(',', i);
        if (j == std::string::npos) j = spec.size();
        std::string tok = spec.substr(i, j - i);
        i = j + 1;
        if (tok.empty()) continue;
        std::size_t dash = tok.find('-');
        if (dash == std::string::npos) {
            int v = std::atoi(tok.c_str());
            if (v >= 0) out.push_back(v);
        } else {
            int a = std::atoi(tok.substr(0, dash).c_str());
            int b = std::atoi(tok.substr(dash + 1).c_str());
            for (int c = std::min(a, b); c <= std::max(a, b); ++c) out.push_back(c);
        }
    }
    return out;
}

std::string fmtCpuList(const std::vector<int>& v) {
    std::string out;
    for (int c : v) {
        if (!out.empty()) out += ',';
        out += std::to_string(c);
    }
    return out;
}

// IRQ-номера USB-аудио контроллеров (xhci_hcd, snd_usb) из /proc/interrupts.
std::vector<int> usbAudioIrqs() {
    std::vector<int> out;
    std::ifstream f("/proc/interrupts");
    std::string line;
    while (std::getline(f, line)) {
        const auto colon = line.find(':');
        if (colon == std::string::npos) continue;
        if (line.find("xhci_hcd") == std::string::npos && line.find("snd_usb") == std::string::npos)
            continue;
        const int irq = std::atoi(line.substr(0, colon).c_str());
        if (irq > 0) out.push_back(irq);
    }
    return out;
}

// Держать /dev/cpu_dma_latency = 0: ядро не уходит в глубокие C-states.
void holdCpuDmaLatency() {
    static bool started = false;
    if (started) return;
    const int fd = ::open("/dev/cpu_dma_latency", O_RDWR);
    if (fd < 0) return;
    const int32_t zero = 0;
    if (::write(fd, &zero, sizeof(zero)) != static_cast<ssize_t>(sizeof(zero))) {
        ::close(fd);
        return;
    }
    started = true;
    // Держим fd открытым до выхода процесса (поток-демон).
    std::thread([fd] {
        std::this_thread::sleep_for(std::chrono::hours(24 * 365));
        ::close(fd);
    }).detach();
}

bool governorIsPerformance() {
    const std::string g = readFile("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor");
    return g == "performance";
}

bool cstatesDisabled() {
    // Все cpuidle state*/disable должны быть 1 (если узлы есть).
    bool any = false;
    for (int cpu = 0; cpu < 64; ++cpu) {
        for (int st = 0; st < 16; ++st) {
            const std::string p = "/sys/devices/system/cpu/cpu" + std::to_string(cpu) +
                                  "/cpuidle/state" + std::to_string(st) + "/disable";
            const std::string v = readFile(p);
            if (v.empty()) continue;
            any = true;
            if (v != "1") return false;
        }
    }
    return any;
}

} // namespace

RtTuneResult applyRtTune(bool silent) {
    RtTuneResult r;

    // Уже применён? (governor=performance, C-states off, rt_runtime=-1, IRQ
    // USB-аудио на RT-ядрах). Тогда не трогаем систему — только держим
    // cpu_dma_latency и сообщаем «alreadyOk».
    const std::string iso = detectIsolatedCpus();
    const std::vector<int> isoV = parseCpuList(iso);
    const std::string irqList = fmtCpuList(isoV);
    const std::string rtRuntime = readFile("/proc/sys/kernel/sched_rt_runtime_us");
    bool irqOk = true;
    for (int irq : usbAudioIrqs()) {
        const std::string aff = readFile("/proc/irq/" + std::to_string(irq) + "/smp_affinity_list");
        if (!aff.empty() && aff != irqList) irqOk = false;
    }
    const bool already = (rtRuntime == "-1") && (isoV.empty() || (irqOk && governorIsPerformance() && cstatesDisabled()));
    if (already) {
        r.applied = false;
        r.alreadyOk = true;
        r.note = "RT tuning already applied";
        if (isRoot()) holdCpuDmaLatency();
        return r;
    }

    if (!isRoot()) {
        r.needRoot = true;
        r.note = "RT tuning needs root (run `sudo sh tools/rt_tune.sh`)";
        if (!silent) std::fprintf(stderr, "MIX.G: %s\n", r.note.c_str());
        return r;
    }

    // --- 1. RT-throttling + watchdog ---
    if (writeFile("/proc/sys/kernel/sched_rt_runtime_us", "-1")) r.applied = true;
    writeFile("/proc/sys/kernel/watchdog", "0");

    // --- 2. IRQ affinity: всё на control-ядра, USB-аудио — на RT-ядра ---
    {
        std::vector<int> ctrl;
        const auto all = parseCpuList(allCpus());
        for (int c : all) if (std::find(isoV.begin(), isoV.end(), c) == isoV.end()) ctrl.push_back(c);
        if (!ctrl.empty()) {
            const std::string ctrlList = fmtCpuList(ctrl);
            DIR* d = ::opendir("/proc/irq");
            if (d) {
                while (dirent* e = ::readdir(d)) {
                    const int irq = std::atoi(e->d_name);
                    if (irq <= 0) continue;
                    writeFile(std::string("/proc/irq/") + e->d_name + "/smp_affinity_list", ctrlList);
                }
                ::closedir(d);
            }
        }
        if (!irqList.empty()) {
            for (int irq : usbAudioIrqs())
                writeFile("/proc/irq/" + std::to_string(irq) + "/smp_affinity_list", irqList);
        }
    }

    // --- 3. governor performance + C-states off ---
    DIR* d = ::opendir("/sys/devices/system/cpu");
    if (d) {
        while (dirent* e = ::readdir(d)) {
            if (std::strncmp(e->d_name, "cpu", 3) != 0 || e->d_name[3] < '0' || e->d_name[3] > '9') continue;
            const std::string base = std::string("/sys/devices/system/cpu/") + e->d_name;
            writeFile(base + "/cpufreq/scaling_governor", "performance");
            for (int st = 0; st < 16; ++st)
                writeFile(base + "/cpuidle/state" + std::to_string(st) + "/disable", "1");
        }
        ::closedir(d);
    }
    // intel_pstate: не даём опускаться ниже максимума (иначе при rare idle
    // частота падает на изолированных ядрах).
    writeFile("/sys/devices/system/cpu/intel_pstate/min_perf_pct", "100");

    // --- 4. cpu_dma_latency = 0 ---
    holdCpuDmaLatency();
    r.applied = true;
    r.note = "RT tuning applied";
    if (!silent) std::fprintf(stderr, "MIX.G: %s\n", r.note.c_str());
    return r;
}

} // namespace mixg
