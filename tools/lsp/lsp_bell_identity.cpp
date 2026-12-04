// Проверка: LSP BELL при gain = 1.0 (0 дБ) — тождество или нет?
// Наш путь считает такую полосу flat и пропускает; LSP её применяет.
#include <lsp-plug.in/dsp/dsp.h>
#include <lsp-plug.in/dsp-units/filters/DynamicFilters.h>
#include <lsp-plug.in/dsp-units/filters/common.h>

#include <cmath>
#include <cstdio>
#include <vector>

int main() {
    ::lsp::dsp::init();
    ::lsp::dspu::DynamicFilters df;
    if (df.init(1) != ::lsp::STATUS_OK) { std::printf("init fail\n"); return 1; }
    df.set_sample_rate(48000);

    ::lsp::dspu::filter_params_t fp{};
    fp.nType    = ::lsp::dspu::FLT_BT_RLC_BELL;
    fp.nSlope   = 1;
    fp.fFreq    = 68.0f;
    fp.fFreq2   = 0.0f;
    fp.fGain    = 1.0f;      // 0 дБ — ЛИНЕЙНЫЙ
    fp.fQuality = 0.7f;
    df.set_params(0, &fp);
    df.set_filter_active(0, true);

    const int N = 64;
    std::vector<float> L(N), out(N), gain(N, 1.0f);
    double maxErr = 0.0;
    for (int blk = 0; blk < 300; ++blk) {
        for (int i = 0; i < N; ++i) {
            const double t = (blk * N + i) / 48000.0;
            L[i] = (float)(0.3 * std::sin(2 * M_PI * 100.0 * t) +
                           0.3 * std::sin(2 * M_PI * 1000.0 * t));
        }
        df.process(0, out.data(), L.data(), gain.data(), N);
        if (blk > 50)
            for (int i = 0; i < N; ++i) {
                const double e = std::fabs((double)out[i] - (double)L[i]);
                if (e > maxErr) maxErr = e;
            }
    }
    std::printf("LSP BELL @ gain=1.0: maxErr = %.3e  %s\n",
                maxErr, maxErr < 1e-4 ? "ТОЖДЕСТВО" : "=> КРАСИТ (не тождество!)");
    return 0;
}
