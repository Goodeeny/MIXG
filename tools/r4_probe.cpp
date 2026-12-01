// Диагностика R4: сравнение plughw(float) / hw(S32) / default(float).
// Назначение — понять, теряется ли уровень из-за конверсии plughw.
// Запуск: g++ -O2 tools/r4_probe.cpp -lasound -o /tmp/r4probe && /tmp/r4probe
#include <alsa/asoundlib.h>
#include <cstdio>
#include <cmath>
#include <cstdint>
#include <vector>

static void probe(const char* dev, snd_pcm_format_t fmt, const char* name) {
    snd_pcm_t* p = nullptr;
    if (snd_pcm_open(&p, dev, SND_PCM_STREAM_CAPTURE, 0) < 0) {
        printf("%-22s открыть не удалось\n", name);
        return;
    }
    snd_pcm_hw_params_t* h;
    snd_pcm_hw_params_alloca(&h);
    snd_pcm_hw_params_any(p, h);
    if (snd_pcm_hw_params_set_access(p, h, SND_PCM_ACCESS_RW_NONINTERLEAVED) < 0
        || snd_pcm_hw_params_set_format(p, h, fmt) < 0) {
        printf("%-22s не поддерживает формат/доступ\n", name);
        snd_pcm_close(p);
        return;
    }
    unsigned ch = 2; snd_pcm_hw_params_set_channels_near(p, h, &ch);
    unsigned r = 48000; snd_pcm_hw_params_set_rate_near(p, h, &r, nullptr);
    snd_pcm_uframes_t per = 96; int d = 1;
    snd_pcm_hw_params_set_period_size_near(p, h, &per, &d);
    if (snd_pcm_hw_params(p, h) < 0) { printf("%-22s hw_params не применились\n", name); snd_pcm_close(p); return; }
    snd_pcm_prepare(p);

    const bool isInt = (fmt == SND_PCM_FORMAT_S32_LE);
    std::vector<float> lf(per), rf(per);
    std::vector<int32_t> li(per), ri(per);
    void* bufsF[2] = { lf.data(), rf.data() };
    void* bufsI[2] = { li.data(), ri.data() };

    double pl = 0, pr = 0;
    for (int i = 0; i < 300; ++i) {
        auto n = snd_pcm_readn(p, isInt ? bufsI : bufsF, per);
        if (n < 0) { snd_pcm_recover(p, static_cast<int>(n), 1); continue; }
        for (snd_pcm_uframes_t k = 0; k < static_cast<snd_pcm_uframes_t>(n); ++k) {
            const double a = isInt ? li[k] / 2147483648.0 : lf[k];
            const double b = isInt ? ri[k] / 2147483648.0 : rf[k];
            pl = std::max(pl, std::fabs(a));
            pr = std::max(pr, std::fabs(b));
        }
    }
    snd_pcm_close(p);
    printf("%-22s пик L=%.4f (%7.1f dB)  R=%.4f (%7.1f dB)\n", name, pl,
           pl > 0 ? 20 * log10(pl) : -999.0, pr, pr > 0 ? 20 * log10(pr) : -999.0);
}

int main() {
    probe("hw:CARD=R4,DEV=0",     SND_PCM_FORMAT_S32_LE,   "hw      S32_LE");
    probe("plughw:CARD=R4,DEV=0", SND_PCM_FORMAT_FLOAT_LE, "plughw  FLOAT");
    probe("default:CARD=R4",      SND_PCM_FORMAT_FLOAT_LE, "default FLOAT");
    return 0;
}
