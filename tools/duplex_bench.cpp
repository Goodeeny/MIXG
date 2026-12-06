// A/B-бенчмарк duplex-транспорта ALSA на одной карте (XR18: in+out = hw:0,0).
// Два режима ожидания:
//   --mode link : snd_pcm_link(in,out) + ОДИН snd_pcm_wait(IN), затем read/write.
//                 (модель RtAudio/JUCE: один связанный стрим, read ждёт вход,
//                  write идёт сразу — фаза общая, дрейфа нет.)
//   --mode wait : ждать ДРАЙВЕР (OUT), вход читать по avail без блокировки.
//                 (модель JACK2: одно ожидание, второе по avail.)
// Печатает одинаковые метрики: xrun/recover, avg/max времени блока, wake,
// и ГЛАВНОЕ — «дрейф»: расхождение числа прочитанных и записанных кадров.
// S32_LE, MMAP_INTERLEAVED, конверсия неважна (копируем байты in->out).
#include <alsa/asoundlib.h>
#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

struct Opts {
    std::string dev = "hw:0,0";
    std::string mode = "wait";
    unsigned ch = 18;
    unsigned rate = 48000;
    unsigned period = 64;
    unsigned periods = 3;
    unsigned seconds = 30;
    int cpu = 1;
    int rtprio = 80;
};

static snd_pcm_t* openPcm(const std::string& dev, bool play, const Opts& o,
                          snd_pcm_uframes_t& perOut) {
    snd_pcm_t* pcm = nullptr;
    const auto st = play ? SND_PCM_STREAM_PLAYBACK : SND_PCM_STREAM_CAPTURE;
    if (snd_pcm_open(&pcm, dev.c_str(), st, 0) < 0) { perror("open"); return nullptr; }
    snd_pcm_hw_params_t* hw;
    snd_pcm_hw_params_alloca(&hw);
    snd_pcm_hw_params_any(pcm, hw);
    if (snd_pcm_hw_params_set_access(pcm, hw, SND_PCM_ACCESS_MMAP_INTERLEAVED) < 0) {
        fprintf(stderr, "no mmap-int\n"); snd_pcm_close(pcm); return nullptr;
    }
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
    if (snd_pcm_hw_params(pcm, hw) < 0) { perror("hw_params"); snd_pcm_close(pcm); return nullptr; }
    snd_pcm_hw_params_get_period_size(hw, &per, nullptr);
    perOut = per;
    snd_pcm_sw_params_t* sw;
    snd_pcm_sw_params_alloca(&sw);
    snd_pcm_sw_params_current(pcm, sw);
    snd_pcm_sw_params_set_start_threshold(pcm, sw, play ? per : 1);
    snd_pcm_sw_params_set_avail_min(pcm, sw, per);
    snd_pcm_sw_params(pcm, sw);
    snd_pcm_prepare(pcm);
    return pcm;
}


int main(int argc, char** argv) {
    Opts o;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto nx = [&]() { return std::string(argv[++i]); };
        if (a == "--mode") o.mode = nx();
        else if (a == "--period") o.period = std::stoul(nx());
        else if (a == "--periods") o.periods = std::stoul(nx());
        else if (a == "--seconds") o.seconds = std::stoul(nx());
        else if (a == "--ch") o.ch = std::stoul(nx());
        else if (a == "--cpu") o.cpu = std::stoi(nx());
        else if (a == "--dev") o.dev = nx();
    }
    const bool linkMode = (o.mode == "link");
    const bool linkRw = (o.mode == "link-rw");
    if (linkRw) o.mode = "link";

    snd_pcm_uframes_t perIn = 0, perOut = 0;
    snd_pcm_t* play = openPcm(o.dev, true, o, perOut);
    snd_pcm_t* cap = openPcm(o.dev, false, o, perIn);
    if (!cap || !play) return 1;

    int linkRc = -999;
    if (linkMode || linkRw) linkRc = snd_pcm_link(cap, play);

    printf("mode=%s period(in=%lu out=%lu) link=%s(%d)\n", o.mode.c_str(),
           (unsigned long)perIn, (unsigned long)perOut,
           linkMode || linkRw ? "req" : "no", linkRc);

    // RT pin
    cpu_set_t set; CPU_ZERO(&set); CPU_SET(o.cpu, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
    sched_param sp{o.rtprio};
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);

    if (linkMode || linkRw) {
        if (linkRw) {
            // RtAudio: в linked-режиме вход стартует выход (по комментарию JUCE).
            snd_pcm_start(cap);
        } else {
            snd_pcm_start(play);
        }
    } else {
        snd_pcm_start(cap);
    }

    const unsigned ch = o.ch;
    const snd_pcm_uframes_t per = perIn;
    std::vector<int32_t> inbuf(ch * per), outbuf(ch * per, 0);

    uint64_t blocks = 0, xr = 0, late2 = 0;
    int64_t maxBlock = 0, maxWake = 0; double avgBlock = 0, avgWake = 0;
    int64_t totalIn = 0, totalOut = 0;
    const auto tStart = std::chrono::steady_clock::now();
    auto prevStart = tStart;
    const int64_t periodUs = 1000000LL * per / o.rate;

    while (std::chrono::steady_clock::now() - tStart < std::chrono::seconds(o.seconds)) {
        const auto w0 = std::chrono::steady_clock::now();
        // --- ОЖИДАНИЕ ---
        if (linkRw) {
            // RtAudio-стиль: link + блокирующие readi/writei, без wait.
        } else if (linkMode) {
            // Link: ждём ДРАЙВЕР (выход), как в RtAudio. Вход синхронен через link;
            // читаем его по avail (неблокирующе) тем же периодом.
            if (snd_pcm_wait(play, -1) < 0) { xr++; snd_pcm_recover(play, -EPIPE, 1); continue; }
        } else {
            // Ждём драйвер — выход.
            if (snd_pcm_wait(play, -1) < 0) { xr++; snd_pcm_recover(play, -EPIPE, 1); continue; }
        }
        const auto w1 = std::chrono::steady_clock::now();
        const int64_t wakeUs = std::chrono::duration_cast<std::chrono::microseconds>(w1 - w0).count();

        // --- ЧТЕНИЕ ---
        const snd_pcm_sframes_t ri = linkRw ? snd_pcm_readi(cap, inbuf.data(), per)
                                            : snd_pcm_mmap_readi(cap, inbuf.data(), per);
        if (ri < 0) {
            if (ri == -EPIPE) { xr++; snd_pcm_recover(cap, -EPIPE, 1); snd_pcm_start(cap); }
            continue;
        }
        if ((snd_pcm_uframes_t)ri < per) { /* недобор */ }
        totalIn += ri;

        // «DSP»: копия in->out (минимум).
        std::memcpy(outbuf.data(), inbuf.data(), sizeof(int32_t) * ch * (size_t)ri);

        // --- ЗАПИСЬ ---
        snd_pcm_sframes_t ro = linkRw ? snd_pcm_writei(play, outbuf.data(), per)
                                      : snd_pcm_mmap_writei(play, outbuf.data(), per);
        if (ro < 0) {
            if (ro == -EPIPE) { xr++; snd_pcm_recover(play, -EPIPE, 1); }
            continue;
        }
        totalOut += ro;

        const auto b1 = std::chrono::steady_clock::now();
        const int64_t blockUs = std::chrono::duration_cast<std::chrono::microseconds>(b1 - w0).count();
        // интервал между стартами блоков > 2 периодов = отставание
        const int64_t dtUs = std::chrono::duration_cast<std::chrono::microseconds>(w0 - prevStart).count();
        if (blocks > 0 && dtUs > 2 * periodUs) late2++;
        prevStart = w0;

        blocks++;
        maxBlock = std::max(maxBlock, blockUs);
        maxWake = std::max(maxWake, wakeUs);
        avgBlock = avgBlock * 0.995 + blockUs * 0.005;
        avgWake = avgWake * 0.995 + wakeUs * 0.005;
    }

    const double budget = 1000000.0 * per / o.rate;
    const int64_t drift = totalIn - totalOut;
    printf("RESULT mode=%s blocks=%llu xrun=%llu late2x=%llu\n",
           o.mode.c_str(), (unsigned long long)blocks, (unsigned long long)xr, (unsigned long long)late2);
    printf("  avgBlock=%.0fus(%.1f%%) maxBlock=%lldus  avgWake=%.0fus maxWake=%lldus (budget %.0fus)\n",
           avgBlock, 100.0 * avgBlock / budget, (long long)maxBlock,
           avgWake, (long long)maxWake, budget);
    printf("  frames in=%lld out=%lld  drift(in-out)=%lld  (==0 => нет дрейфа)\n",
           (long long)totalIn, (long long)totalOut, (long long)drift);

    snd_pcm_close(cap); snd_pcm_close(play);
    return 0;
}
