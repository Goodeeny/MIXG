// Диагностика XR18: что карта реально отдаёт для периода 64 и 96.
// Печатает period_size / buffer_size / periods и границы, которые она
// принимает. Ничего не открывает эксклюзивно — движок должен быть выключен.
#include <alsa/asoundlib.h>

#include <cstdio>
#include <initializer_list>

static void probe(const char* dev, unsigned sw_period, unsigned rate) {
    snd_pcm_t* pcm = nullptr;
    if (snd_pcm_open(&pcm, dev, SND_PCM_STREAM_PLAYBACK, 0) < 0) {
        std::printf("%s: open FAILED\n", dev);
        return;
    }
    snd_pcm_hw_params_t* hw = nullptr;
    snd_pcm_hw_params_alloca(&hw);
    snd_pcm_hw_params_any(pcm, hw);

    snd_pcm_uframes_t perMin, perMax, bufMin, bufMax;
    snd_pcm_hw_params_get_period_size_min(hw, &perMin, nullptr);
    snd_pcm_hw_params_get_period_size_max(hw, &perMax, nullptr);
    snd_pcm_hw_params_get_buffer_size_min(hw, &bufMin);
    snd_pcm_hw_params_get_buffer_size_max(hw, &bufMax);
    std::printf("%s (rate %u): period [%lu..%lu]  buffer [%lu..%lu]\n",
                dev, rate, (unsigned long)perMin, (unsigned long)perMax,
                (unsigned long)bufMin, (unsigned long)bufMax);

    snd_pcm_hw_params_set_format(pcm, hw, SND_PCM_FORMAT_FLOAT_LE);
    snd_pcm_hw_params_set_channels(pcm, hw, 18);
    unsigned r = rate;
    snd_pcm_hw_params_set_rate_near(pcm, hw, &r, nullptr);

    snd_pcm_uframes_t per = sw_period;
    int dir = 0;
    snd_pcm_hw_params_set_period_size_near(pcm, hw, &per, &dir);
    unsigned nper = 4;
    snd_pcm_hw_params_set_periods_near(pcm, hw, &nper, nullptr);

    if (snd_pcm_hw_params(pcm, hw) < 0) {
        std::printf("  hw_params FAILED\n");
        snd_pcm_close(pcm);
        return;
    }
    snd_pcm_uframes_t actPer = 0, actBuf = 0;
    unsigned actPerN = 0, actRate = 0;
    snd_pcm_hw_params_get_period_size(hw, &actPer, nullptr);
    snd_pcm_hw_params_get_buffer_size(hw, &actBuf);
    snd_pcm_hw_params_get_periods(hw, &actPerN, nullptr);
    snd_pcm_hw_params_get_rate(hw, &actRate, nullptr);
    std::printf("  requested period %u -> actual period %lu | buffer %lu | periods %u | rate %u\n",
                sw_period, (unsigned long)actPer, (unsigned long)actBuf, actPerN, actRate);
    std::printf("  buffer/period = %g\n", (double)actBuf / (double)actPer);
    snd_pcm_close(pcm);
}

int main() {
    // Что карта реально даёт для capture при разных периодах
    for (unsigned p : {64u, 96u}) {
        std::printf("=== %u ===\n", p);
        probe("plughw:0,0", p, 48000);
    }
    return 0;
}
