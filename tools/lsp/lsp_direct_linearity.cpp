// Прямой LSP: один Equalizer, BELL, без моей обвязки.
// Если нелинейность есть и тут — виноват LSP-код/сборка.
// Если чисто — виноват мой Peq8/EQ8.
#include <lsp-plug.in/dsp/dsp.h>
#include <lsp-plug.in/dsp-units/filters/Equalizer.h>
#include <lsp-plug.in/dsp-units/filters/common.h>

#include <cmath>
#include <cstdio>
#include <vector>

int main() {
    ::lsp::dsp::init();
    const int N = 64;
    const double w = 2 * M_PI * 1000.0 / 48000.0;

    for (float gainDb : {0.0f, 12.0f}) {
        ::lsp::dspu::Equalizer eq;
        eq.init(8, 12, nullptr);
        eq.set_mode(::lsp::dspu::EQM_IIR);
        eq.set_sample_rate(48000);

        ::lsp::dspu::filter_params_t fp{};
        fp.nType = ::lsp::dspu::FLT_BT_RLC_BELL;
        fp.nSlope = 1;
        fp.fFreq = 1000.0f;
        fp.fFreq2 = 0.0f;
        fp.fGain = std::pow(10.0f, gainDb / 20.0f);
        fp.fQuality = 1.0f;
        eq.set_params(3, &fp);

        std::vector<float> L(N);
        std::vector<double> out;
        double ph = 0.0;
        for (int blk = 0; blk < 900; ++blk) {
            for (int i = 0; i < N; ++i) {
                L[i] = (float)(0.05 * std::sin(ph));
                ph += w;
            }
            eq.process(L.data(), L.data(), N);
            if (blk > 700) for (int i = 0; i < N; ++i) out.push_back(L[i]);
        }

        double ph2 = ph - (double)out.size() * w;
        double ss = 0, cc = 0, sc2 = 0, so = 0, co = 0;
        for (double o : out) {
            const double s = std::sin(ph2), c = std::cos(ph2);
            ss += s * s; cc += c * c; sc2 += s * c;
            so += o * s; co += o * c;
            ph2 += w;
        }
        const double det = ss * cc - sc2 * sc2;
        const double A = (so * cc - co * sc2) / det;
        const double B = (co * ss - so * sc2) / det;

        ph2 = ph - (double)out.size() * w;
        double err2 = 0, sig2 = 0;
        for (double o : out) {
            const double m = A * std::sin(ph2) + B * std::cos(ph2);
            err2 += (o - m) * (o - m); sig2 += m * m;
            ph2 += w;
        }
        std::printf("LSP напрямую, gain %+5.1f dB: амплитуда %.4f (x%.2f), нелинейность %.1f dB\n",
                    gainDb, std::sqrt(A * A + B * B),
                    std::sqrt(A * A + B * B) / 0.05,
                    10 * std::log10(err2 > 0 ? err2 / (sig2 > 0 ? sig2 : 1) : 1e-30));
    }
    return 0;
}
