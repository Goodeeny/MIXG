// Прямой ALSA-probe: проверяет период и дрейф между входом и выходом XR18
// без PipeWire. Делает МИНИМУМ: открывает hw:0,0 S32 в обе стороны, просит
// заданный период, печатает фактический, и крутит read/write N секунд,
// считая recover (xrun) и задержку блока. Для mmap берём readi/writei —
// они работают на INTERLEAVED без ручной работы с areas.
#include <alsa/asoundlib.h>
#include <pthread.h>
#include <sched.h>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

struct Opts {
    std::string in = "hw:0,0";
    std::string out = "hw:0,0";
    unsigned ch = 18;
    unsigned rate = 48000;
    unsigned period = 64;
    unsigned periods = 3;
    unsigned seconds = 30;
    int cpu = 1;
    int rtprio = 80;
};

static snd_pcm_t* openPcm(const std::string& name, bool play, const Opts& o, unsigned& chOut,
                          snd_pcm_uframes_t& perOut, bool& mmap) {
    snd_pcm_t* pcm = nullptr;
    const auto st = play ? SND_PCM_STREAM_PLAYBACK : SND_PCM_STREAM_CAPTURE;
    if (snd_pcm_open(&pcm, name.c_str(), st, 0) < 0) { perror("snd_pcm_open"); return nullptr; }
    snd_pcm_hw_params_t* hw;
    snd_pcm_hw_params_alloca(&hw);
    snd_pcm_hw_params_any(pcm, hw);
    mmap = snd_pcm_hw_params_set_access(pcm, hw, SND_PCM_ACCESS_MMAP_INTERLEAVED) == 0;
    if (!mmap) snd_pcm_hw_params_set_access(pcm, hw, SND_PCM_ACCESS_RW_INTERLEAVED);
    snd_pcm_hw_params_set_format(pcm, hw, SND_PCM_FORMAT_S32_LE);
    unsigned ch = o.ch;
    snd_pcm_hw_params_set_channels_near(pcm, hw, &ch);
    unsigned r = o.rate;
    snd_pcm_hw_params_set_rate_near(pcm, hw, &r, nullptr);
    snd_pcm_uframes_t per = o.period;
    int dir = 0;
    snd_pcm_hw_params_set_period_size_near(pcm, hw, &per, &dir);
    unsigned np = o.periods;
    snd_pcm_hw_params_set_periods_near(pcm, hw, &np, nullptr);
    if (snd_pcm_hw_params(pcm, hw) < 0) { perror("snd_pcm_hw_params"); snd_pcm_close(pcm); return nullptr; }
    snd_pcm_hw_params_get_period_size(hw, &per, nullptr);
    snd_pcm_hw_params_get_channels(hw, &ch);
    snd_pcm_hw_params_get_periods(hw, &np, nullptr);
    chOut = ch;
    perOut = per;
    snd_pcm_sw_params_t* sw;
    snd_pcm_sw_params_alloca(&sw);
    snd_pcm_sw_params_current(pcm, sw);
    snd_pcm_sw_params_set_start_threshold(pcm, sw, play ? per : 1);
    snd_pcm_sw_params_set_avail_min(pcm, sw, per);
    snd_pcm_sw_params(pcm, sw);
    snd_pcm_prepare(pcm);
    printf("  %s %s: %uch, period %lu, periods %u, %s\n", play ? "PLAY" : "CAP", name.c_str(),
           ch, (unsigned long)per, np, mmap ? "mmap" : "rw");
    return pcm;
}

static void pin(int cpu, int prio) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
    sched_param sp{prio};
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
}

int main(int argc, char** argv) {
    Opts o;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto nx = [&]() { return std::string(argv[++i]); };
        if (a == "--period") o.period = std::stoul(nx());
        else if (a == "--periods") o.periods = std::stoul(nx());
        else if (a == "--seconds") o.seconds = std::stoul(nx());
        else if (a == "--ch") o.ch = std::stoul(nx());
        else if (a == "--cpu") o.cpu = std::stoi(nx());
        else if (a == "--in") o.in = nx();
        else if (a == "--out") o.out = nx();
    }
    unsigned inCh = 0, outCh = 0;
    snd_pcm_uframes_t inPer = 0, outPer = 0;
    bool mmapIn = false, mmapOut = false;
    snd_pcm_t* cap = openPcm(o.in, false, o, inCh, inPer, mmapIn);
    snd_pcm_t* play = openPcm(o.out, true, o, outCh, outPer, mmapOut);
    if (!cap || !play) return 1;
    if (inPer != outPer)
        printf("!! ПЕРИОДЫ РАЗНЫЕ: in=%lu out=%lu — дрейф неизбежен\n",
               (unsigned long)inPer, (unsigned long)outPer);

    pin(o.cpu, o.rtprio);
    snd_pcm_start(cap);

    std::vector<int32_t> bi(inCh * inPer, 0), bo(outCh * outPer, 0);
    const auto tStart = std::chrono::steady_clock::now();
    const auto pDur = std::chrono::microseconds(1000000LL * o.period / o.rate);
    auto nextWake = tStart + pDur;

    uint64_t blocks = 0, xrun = 0;
    int64_t maxUs = 0; double avgUs = 0;
    int64_t maxWakeUs = 0; double avgWakeUs = 0;
    while (std::chrono::steady_clock::now() - tStart < std::chrono::seconds(o.seconds)) {
        // Ждём готовности данных (как драйвер будит) — блокирующе.
        if (snd_pcm_wait(cap, -1) < 0) { xrun++; snd_pcm_drop(cap); snd_pcm_prepare(cap); snd_pcm_start(cap); continue; }
        const auto w0 = std::chrono::steady_clock::now();
        snd_pcm_sframes_t ri = snd_pcm_mmap_readi(cap, bi.data(), inPer);
        if (ri < 0) {
            if (ri == -EPIPE) { xrun++; snd_pcm_recover(cap, (int)ri, 1); snd_pcm_start(cap); }
            continue;
        }
        if (snd_pcm_avail_update(play) < (snd_pcm_sframes_t)outPer) snd_pcm_wait(play, -1);
        snd_pcm_sframes_t ro = snd_pcm_mmap_writei(play, bo.data(), outPer);
        if (ro < 0) {
            if (ro == -EPIPE) { xrun++; snd_pcm_recover(play, (int)ro, 1); }
            continue;
        }
        const auto w1 = std::chrono::steady_clock::now();
        const auto us = std::chrono::duration_cast<std::chrono::microseconds>(w1 - w0).count();
        blocks++;
        maxUs = std::max<int64_t>(maxUs, us);
        avgUs = avgUs * 0.995 + us * 0.005;
        (void)nextWake; (void)maxWakeUs; (void)avgWakeUs;
    }
    const double budget = 1e6 * o.period / o.rate;
    printf("\nИТОГО (%u сек, period %u = %.0f мкс):\n", o.seconds, o.period, budget);
    printf("  блоков=%llu  xrun/recover=%llu  avg блок=%.0f мкс (%.1f%%)  max=%.0f мкс\n",
           (unsigned long long)blocks, (unsigned long long)xrun, avgUs, 100.0 * avgUs / budget,
           (double)maxUs);
    snd_pcm_close(cap); snd_pcm_close(play);
    return 0;
}
