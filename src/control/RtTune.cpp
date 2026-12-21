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
    // Глубокие C-states (state1..) — disable=1; POLL (state0) — оставляем
    // включённым (disable=0): это busy-wait без реального сна, он безопасен
    // для RT и позволяет не терять частоту при редком idle.
    bool any = false;
    for (int cpu = 0; cpu < 64; ++cpu) {
        for (int st = 0; st < 16; ++st) {
            const std::string base = "/sys/devices/system/cpu/cpu" + std::to_string(cpu) +
                                     "/cpuidle/state" + std::to_string(st);
            const std::string v = readFile(base + "/disable");
            if (v.empty()) continue;
            any = true;
            const std::string nm = readFile(base + "/name");
            const bool poll = (st == 0) || (nm == "POLL");
            if (poll) { if (v != "0") return false; }
            else      { if (v != "1") return false; }
        }
    }
    return any;
}

// Минимальная частота поднята на максимум (intel_pstate/ondemand не роняет
// частоту изолированных ядер при редком idle → нет XRUN/латентности).
bool freqPinnedToMax() {
    bool any = false;
    for (int cpu = 0; cpu < 64; ++cpu) {
        const std::string base = "/sys/devices/system/cpu/cpu" + std::to_string(cpu) + "/cpufreq";
        const std::string mn = readFile(base + "/scaling_min_freq");
        if (mn.empty()) continue;
        any = true;
        const std::string mx = readFile(base + "/cpuinfo_max_freq");
        if (!mx.empty() && mn != mx) return false;
    }
    return any;
}

// Поднять scaling_min_freq на cpuinfo_max_freq (если узлы есть).
void pinFreqToMax() {
    for (int cpu = 0; cpu < 64; ++cpu) {
        const std::string base = "/sys/devices/system/cpu/cpu" + std::to_string(cpu) + "/cpufreq";
        const std::string mx = readFile(base + "/cpuinfo_max_freq");
        if (mx.empty()) continue;
        writeFile(base + "/scaling_min_freq", mx);
    }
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
    const bool already = (rtRuntime == "-1") && (isoV.empty() || (irqOk && governorIsPerformance() && cstatesDisabled() && freqPinnedToMax()));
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

    // --- 3. governor performance + C-states off (POLL оставляем) + freq=max ---
    DIR* d = ::opendir("/sys/devices/system/cpu");
    if (d) {
        while (dirent* e = ::readdir(d)) {
            if (std::strncmp(e->d_name, "cpu", 3) != 0 || e->d_name[3] < '0' || e->d_name[3] > '9') continue;
            const std::string base = std::string("/sys/devices/system/cpu/") + e->d_name;
            writeFile(base + "/cpufreq/scaling_governor", "performance");
            for (int st = 0; st < 16; ++st) {
                const std::string sb = base + "/cpuidle/state" + std::to_string(st);
                const std::string nm = readFile(sb + "/name");
                // POLL (state0) не отключаем (busy-wait, безопасен для RT),
                // глубокие C-states (C1E/C6/C8/C10…) — отключаем.
                const bool poll = (st == 0) || (nm == "POLL");
                writeFile(sb + "/disable", poll ? "0" : "1");
            }
        }
        ::closedir(d);
    }
    // intel_pstate: не даём опускаться ниже максимума (иначе при rare idle
    // частота падает на изолированных ядрах).
    writeFile("/sys/devices/system/cpu/intel_pstate/min_perf_pct", "100");
    writeFile("/sys/devices/system/cpu/intel_pstate/max_perf_pct", "100");
    // cpufreq: scaling_min_freq = cpuinfo_max_freq (поднимает частоту на 100 %).
    pinFreqToMax();

    // --- 4. cpu_dma_latency = 0 ---
    holdCpuDmaLatency();
    r.applied = true;
    r.note = "RT tuning applied";
    if (!silent) std::fprintf(stderr, "MIX.G: %s\n", r.note.c_str());
    return r;
}

} // namespace mixg
