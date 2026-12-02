// MIX.G — генератор тестового многоканального сигнала в ALSA.
//
// Зачем: нужен живой источник без железа. Пишет N каналов в PCM-устройство,
// чтобы движок (или snd-aloop) принял их как входы пульта.
//
// Каналы по умолчанию (4):
//   1 — синус 440 Гц, −6 дБ
//   2 — синус 1000 Гц, −18 дБ (тише — проверить разные уровни)
//   3 — kick: короткий «бросок» 55 Гц с быстрым затуханием, каждые 0.5 с
//   4 — snare: шумовой всплеск с полосовым окном, между kick
//
// Формат: S16_LE interleaved — понимает и snd-aloop, и большинство карт.
//
//   siggen -D hw:Loopback,0,0 -c 4 -r 48000 -p 256
//   siggen -D default -c 2            # проверка на системной карте
#include <alsa/asoundlib.h>

#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <vector>

static volatile sig_atomic_t g_stop = 0;
static void onSignal(int) { g_stop = 1; }

namespace {

struct Rng {
    uint32_t s = 0x12345678u;
    uint32_t next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
    // Белый шум в [-1, 1).
    float noise() { return (static_cast<int32_t>(next()) / 2147483648.0f); }
};

constexpr double kPi = 3.14159265358979323846;

} // namespace

int main(int argc, char** argv) {
    const char* dev = "default";
    unsigned ch = 4, rate = 48000;
    snd_pcm_uframes_t period = 256;

    for (int i = 1; i < argc; ++i) {
        const char* a = argv[i];
        auto next = [&](const char* def) -> const char* { return (i + 1 < argc) ? argv[++i] : def; };
        if      (!std::strcmp(a, "-D")) dev    = next("default");
        else if (!std::strcmp(a, "-c")) ch     = static_cast<unsigned>(std::atoi(next("4")));
        else if (!std::strcmp(a, "-r")) rate   = static_cast<unsigned>(std::atoi(next("48000")));
        else if (!std::strcmp(a, "-p")) period = static_cast<snd_pcm_uframes_t>(std::atoi(next("256")));
        else if (!std::strcmp(a, "-h") || !std::strcmp(a, "--help")) {
            std::printf("siggen -D <pcm> [-c ch] [-r rate] [-p period]\n"
                        "  канал 1: синус 440 Гц −6 дБ\n"
                        "  канал 2: синус 1 кГц −18 дБ\n"
                        "  канал 3: kick (55 Гц)\n"
                        "  канал 4: snare (шум)\n");
            return 0;
        }
    }

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);

    snd_pcm_t* pcm = nullptr;
    int rc = snd_pcm_open(&pcm, dev, SND_PCM_STREAM_PLAYBACK, 0);
    if (rc < 0) {
        std::fprintf(stderr, "siggen: open %s: %s\n", dev, snd_strerror(rc));
        return 1;
    }

    snd_pcm_hw_params_t* hw;
    snd_pcm_hw_params_alloca(&hw);
    snd_pcm_hw_params_any(pcm, hw);
    if ((rc = snd_pcm_hw_params_set_access(pcm, hw, SND_PCM_ACCESS_RW_INTERLEAVED)) < 0 ||
        (rc = snd_pcm_hw_params_set_format(pcm, hw, SND_PCM_FORMAT_S16_LE)) < 0 ||
        (rc = snd_pcm_hw_params_set_channels(pcm, hw, ch)) < 0 ||
        (rc = snd_pcm_hw_params_set_rate(pcm, hw, rate, 0)) < 0 ||
        (rc = snd_pcm_hw_params_set_period_size_near(pcm, hw, &period, nullptr)) < 0 ||
        (rc = snd_pcm_hw_params(pcm, hw)) < 0) {
        std::fprintf(stderr, "siggen: hw_params: %s\n", snd_strerror(rc));
        snd_pcm_close(pcm);
        return 1;
    }

    const unsigned nch = ch;
    std::vector<int16_t> buf(period * nch);

    // Состояние генераторов.
    double phase[8] = {0};
    Rng rng;
    // Ударные: отсчитываем время от старта и запускаем огибающие по сетке.
    const long long kickEvery  = static_cast<long long>(rate * 0.5);   // 0.5 с (120 BPM)
    const long long snareEvery = kickEvery;                            // snare на «два»
    const long long kickLen    = static_cast<long long>(rate * 0.18);
    const long long snareLen   = static_cast<long long>(rate * 0.12);
    long long n = 0;
    long long kickAt = 0, snareAt = snareEvery / 2;   // snare — в середине между kick
    // Уровни синусов (линейные): −6 дБ и −18 дБ.
    const double a1 = std::pow(10.0, -6.0 / 20.0) * 0.7;
    const double a2 = std::pow(10.0, -18.0 / 20.0) * 0.7;

    std::fprintf(stderr, "siggen: %s  %u ch @ %u Гц, период %lu  (Ctrl+C — стоп)\n",
                 dev, nch, rate, static_cast<unsigned long>(period));

    while (!g_stop) {
        for (snd_pcm_uframes_t i = 0; i < period; ++i) {
            double s[8] = {0, 0, 0, 0, 0, 0, 0, 0};

            // CH1: синус 440 Гц.
            s[0] = a1 * std::sin(phase[0]);
            phase[0] += 2 * kPi * 440.0 / rate;
            // CH2: синус 1 кГц, тише.
            s[1] = a2 * std::sin(phase[1]);
            phase[1] += 2 * kPi * 1000.0 / rate;

            // CH3: kick — синус с падающей частотой и огибающей.
            {
                const long long since = n - kickAt;
                if (since >= 0 && since < kickLen) {
                    const double x = static_cast<double>(since) / kickLen;    // 0..1
                    const double f = 150.0 - 95.0 * x;                         // 150→55 Гц
                    const double env = std::exp(-x * 6.0);
                    phase[2] += 2 * kPi * f / rate;
                    s[2] = 0.9 * env * std::sin(phase[2]);
                } else if (since >= kickLen) {
                    kickAt += kickEvery;
                }
            }

            // CH4: snare — шум с огибающей, между kick.
            {
                const long long since = n - snareAt;
                if (since >= 0 && since < snareLen) {
                    const double x = static_cast<double>(since) / snareLen;
                    const double env = std::exp(-x * 9.0);
                    s[3] = 0.5 * env * rng.noise();
                } else if (since >= snareLen) {
                    snareAt += snareEvery;
                }
            }

            for (unsigned c = 0; c < nch; ++c) {
                double v = c < 8 ? s[c] : 0.0;
                if (v > 1.0) v = 1.0;
                if (v < -1.0) v = -1.0;
                buf[i * nch + c] = static_cast<int16_t>(v * 32767.0);
            }

            ++n;
        }

        snd_pcm_sframes_t w = snd_pcm_writei(pcm, buf.data(), period);
        if (w < 0) {
            // Не обрываемся из-за недобора/переполнения — переподготовимся.
            std::fprintf(stderr, "siggen: write: %s — recover\n", snd_strerror(static_cast<int>(w)));
            snd_pcm_recover(pcm, static_cast<int>(w), 1);
        }
    }

    snd_pcm_drain(pcm);
    snd_pcm_close(pcm);
    std::fprintf(stderr, "siggen: остановлен\n");
    return 0;
}
