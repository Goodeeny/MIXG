#include <alsa/asoundlib.h>
#include <stdio.h>

int main(int argc, char** argv) {
    snd_pcm_t* p = 0;
    int r = snd_pcm_open(&p, argv[1], SND_PCM_STREAM_PLAYBACK, SND_PCM_NONBLOCK);
    printf("open %s: %d (%s)\n", argv[1], r, r < 0 ? snd_strerror(r) : "ok");
    if (r < 0) return 0;

    snd_pcm_hw_params_t* h;
    snd_pcm_hw_params_alloca(&h);
    r = snd_pcm_hw_params_any(p, h);                                          printf("  hw_params_any: %d\n", r);
    r = snd_pcm_hw_params_set_access(p, h, SND_PCM_ACCESS_RW_NONINTERLEAVED); printf("  set_access:    %d\n", r);
    r = snd_pcm_hw_params_set_format(p, h, SND_PCM_FORMAT_FLOAT_LE);          printf("  set_format:    %d\n", r);
    unsigned ch = 2;
    r = snd_pcm_hw_params_set_channels_near(p, h, &ch);                       printf("  set_ch:        %d -> %u\n", r, ch);
    unsigned rate = 48000;
    r = snd_pcm_hw_params_set_rate_near(p, h, &rate, 0);                      printf("  set_rate:      %d -> %u\n", r, rate);
    snd_pcm_uframes_t per = 64;
    int d = 1;
    r = snd_pcm_hw_params_set_period_size_near(p, h, &per, &d);               printf("  set_period:    %d -> %lu\n", r, per);
    unsigned np = 3;
    r = snd_pcm_hw_params_set_periods_near(p, h, &np, 0);                     printf("  set_periods:   %d -> %u\n", r, np);
    r = snd_pcm_hw_params(p, h);                                              printf("  hw_params:     %d\n", r);
    snd_pcm_close(p);
    return 0;
}
