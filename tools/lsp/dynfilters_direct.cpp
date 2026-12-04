// DynamicFilters напрямую: BELL 60 Гц, gain=2.0 (+6 дБ), gain-кривая = 2.0.
// Ожидание: выход = вход * 2. Проверяем, что даёт сам LSP.
#include <lsp-plug.in/dsp/dsp.h>
#include <lsp-plug.in/dsp-units/filters/DynamicFilters.h>
#include <lsp-plug.in/dsp-units/filters/common.h>

#include <cmath>
#include <cstdio>
#include <vector>

int main() {
    ::lsp::dsp::init();
    ::lsp::dspu::DynamicFilters df;
    df.init(1);
    df.set_sample_rate(48000);

    ::lsp::dspu::filter_params_t fp{};
    fp.nType = ::lsp::dspu::FLT_BT_RLC_BELL;
    fp.nSlope = 1;
    fp.fFreq = 60.0f;
    fp.fFreq2 = 60.0f;
    fp.fGain = 2.0f;      // +6 дБ, ЛИНЕЙНЫЙ
    fp.fQuality = 1.0f;
    df.set_params(0, &fp);
    df.set_filter_active(0, true);

    const int N = 64;
    const double w = 2 * M_PI * 60.0 / 48000.0;
    std::vector<float> L(N), out(N), gain(N);
    double ph = 0.0, peak = 0.0;
    for (int b = 0; b < 2000; ++b) {
        for (int i = 0; i < N; ++i) {
            L[i] = (float)(0.3 * std::sin(ph)); ph += w;
            gain[i] = 1.995262f;
        }
        df.process(0, L.data(), L.data(), gain.data(), N);  // IN-PLACE
        if (b > 1600)
            for (int i = 0; i < N; ++i) peak = std::fmax(peak, std::fabs((double)L[i]));
    }
    std::printf("LSP DynamicFilters: вход 0.3, gain=2.0 -> пик %.4f (ожидание 0.6)\n", peak);
    return 0;
}
