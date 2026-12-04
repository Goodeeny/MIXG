// Изолированно: один LSP Equalizer, BELL gain=1.0 (0 дБ), вход 0.05.
// Ожидание: выход 0.05. Если 0.025 — LSP делит на 2.
#include <lsp-plug.in/dsp/dsp.h>
#include <lsp-plug.in/dsp-units/filters/Equalizer.h>
#include <lsp-plug.in/dsp-units/filters/common.h>

#include <cmath>
#include <cstdio>
#include <vector>

int main() {
    ::lsp::dsp::init();
    ::lsp::dspu::Equalizer eq;
    if (!eq.init(8, 12, nullptr)) { std::printf("init fail\n"); return 1; }
    eq.set_mode(::lsp::dspu::EQM_IIR);
    eq.set_sample_rate(48000);

    ::lsp::dspu::filter_params_t fp{};
    fp.nType = ::lsp::dspu::FLT_BT_RLC_BELL;
    fp.nSlope = 0;
    fp.fFreq = 1000.0f;
    fp.fFreq2 = 0.0f;
    fp.fGain = 1.0f;
    fp.fQuality = 0.7f;
    eq.set_params(3, &fp);

    const int N = 64;
    std::vector<float> L(N);
    double ph = 0.0;
    double peak = 0.0;
    for (int blk = 0; blk < 400; ++blk) {
        for (int i = 0; i < N; ++i) { L[i] = (float)(0.05 * std::sin(ph)); ph += 2*M_PI*1000.0/48000.0; }
        eq.process(L.data(), L.data(), N);
        if (blk > 200) for (int i = 0; i < N; ++i) peak = std::fmax(peak, std::fabs((double)L[i]));
    }
    std::printf("вход 0.05 -> пик выхода %.6f  %s\n", peak,
                std::fabs(peak - 0.05) < 1e-3 ? "OK" : (peak < 0.03 ? "ДЕЛИТ НА 2" : "ИСКАЖЕНИЕ"));
}
