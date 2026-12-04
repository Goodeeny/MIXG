// Диагностика Analyzer: сколько блоков нужно до первого спектра.
#include <lsp-plug.in/dsp/dsp.h>
#include <lsp-plug.in/dsp-units/util/Analyzer.h>

#include <cmath>
#include <cstdio>
#include <vector>

int main() {
    ::lsp::dsp::init();
    const int sr = 48000, n = 2048;
    ::lsp::dspu::Analyzer an;
    an.init(1, 11, (size_t)sr * 2, 20.0f, 0);
    an.set_sample_rate((size_t)sr);
    an.set_rate((float)sr / (float)n);
    an.set_activity(true);

    std::printf("rank=%zu rate=%.1f\n", an.get_rank(), an.get_rate());

    float frq[128];
    uint32_t idx[128];
    an.get_frequencies(frq, idx, 20.0f, 20000.0f, 128, false);
    std::printf("freqs: first=%.1f last=%.1f mid=%.1f\n", frq[0], frq[127], frq[64]);

    std::vector<float> buf(n);
    double ph = 0.0;
    for (int b = 1; b <= 60; ++b) {
        for (int i = 0; i < n; ++i) {
            buf[i] = 0.5f * std::sin((float)ph);
            ph += 2.0 * M_PI * 1000.0 / sr;
        }
        const float* in[1] = { buf.data() };
        an.process(in, (size_t)n);
        if (b % 10 == 0) {
            float spec[128];
            bool ok = an.get_spectrum(0, spec, idx, 128);
            int pk = 0;
            for (int i = 1; i < 128; ++i) if (spec[i] > spec[pk]) pk = i;
            std::printf("b=%2d ok=%d peak %.1f Hz val=%.6f\n", b, (int)ok, frq[pk], spec[pk]);
        }
    }
}
