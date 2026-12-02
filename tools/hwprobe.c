// Диагностика: почему движок даёт миллионы xrun на hw-устройстве.
// Прямой цикл ALSA без MIX.G — сравниваем параметры и поведение записи.
#include <alsa/asoundlib.h>

#include <cstdio>
#include <cstring>

int main(int argc, char** argv) {
    const char* dev = argc > 1 ? argv[1] : "hw:CARD=HID,DEV=0";
    snd_pcm_t* p = nullptr;
    int rc = snd_pcm_open(&p, dev, SND_PCM_STREAM_PLAYBACK, 0);
    std::printf("open %s = %d (%s)\n", dev, rc, snd_strerror(rc));
    if (rc < 0) return 1;

    snd_pcm_hw_params_t* hw;
    snd_pcm_hw_params_alloca(&hw);
    snd_pcm_hw_params_any(p, hw);

    const int a = snd_pcm_hw_params_set_access(p, hw, SND_PCM_ACCESS_RW_NONINTERLEAVED);
    const int f = snd_pcm_hw_params_set_format(p, hw, SND_PCM_FORMAT_FLOAT);
    std::printf("access NONINTERLEAVED = %d, format FLOAT = %d\n", a, f);

    unsigned ch = 2, r = 48000;
    snd_pcm_hw_params_set_channels_near(p, hw, &ch);
    snd_pcm_hw_params_set_rate_near(p, hw, &r, nullptr);

    snd_pcm_uframes_t per = 64;
    int dir = 1;
    snd_pcm_hw_params_set_period_size_near(p, hw, &per, &dir);

    snd_pcm_uframes_t mn = 0, mx = 0;
    snd_pcm_hw_params_get_period_size_min(hw, &mn, &dir);
    snd_pcm_hw_params_get_period_size_max(hw, &mx, &dir);

    rc = snd_pcm_hw_params(p, hw);
    std::printf("hw_params = %d (%s)\n", rc, snd_strerror(rc));
    if (rc < 0) { snd_pcm_close(p); return 1; }

    snd_pcm_uframes_t actual = 0;
    snd_pcm_hw_params_get_period_size(hw, &actual, &dir);
    std::printf("period: requested=%lu actual=%lu min=%lu max=%lu\n",
                static_cast<unsigned long>(per), static_cast<unsigned long>(actual),
                static_cast<unsigned long>(mn), static_cast<unsigned long>(mx));

    snd_pcm_prepare(p);

    float L[4096] = {}, R[4096] = {};
    void* bufs[2] = { L, R };
    int ok = 0;
    for (int i = 0; i < 10; ++i) {
        const int w = static_cast<int>(snd_pcm_writen(p, bufs, actual));
        if (w < 0) {
            std::printf("write %d: %s | state=%s\n", i, snd_strerror(w),
                        snd_pcm_state_name(snd_pcm_state(p)));
            break;
        }
        ++ok;
    }
    std::printf("writes ok = %d\n", ok);
    snd_pcm_close(p);
    return 0;
}
