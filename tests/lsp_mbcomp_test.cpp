// Тест LSP Multiband Compressor: громкий многотональный сигнал → полосы
// сжимаются (GR<0), сигнал проходит (не тишина), стабильно, без NaN.
#include "dsp/Kernel.h"
#include "dsp/LspMbComp.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <new>
using namespace mixg;

int main() {
    const KernelDesc* d = dsp::lspMbCompDesc();
    if (!d) { printf("SKIP no lsp\n"); return 0; }
    void* st = ::operator new(d->state_bytes, std::align_val_t(16));
    std::memset(st, 0, d->state_bytes);
    if (!d->init(st, 48000)) { printf("init fail\n"); return 1; }
    float v[64]; for (int i = 0; i < d->n_params; ++i) v[i] = d->params[i].def;
    // жёсткая компрессия: все полосы thr 0.5 (-6dB), ratio 10
    for (int b = 0; b < 3; ++b) { v[dsp::lspmbparam::band(b,0)] = -40.f; v[dsp::lspmbparam::band(b,1)] = 10.f; }
    d->set(st, v, false);

    const int N = 64; static float L[N], R[N];
    double pk = 0; bool nan = false;
    for (int blk = 0; blk < 800; ++blk) {
        for (int i = 0; i < N; ++i) {
            const int idx = blk*N+i;
            float x = 0.6f*std::sin(2*M_PI*100*idx/48000.0)   // low
                    + 0.6f*std::sin(2*M_PI*1000*idx/48000.0)  // mid
                    + 0.6f*std::sin(2*M_PI*8000*idx/48000.0); // high
            L[i] = R[i] = x;
        }
        ScParams sc{}; d->process(st, L, R, N, sc);
        if (blk > 400) for (int i = 0; i < N; ++i) { if (!std::isfinite(L[i])) nan=true; pk = std::max(pk, (double)std::fabs(L[i])); }
    }
    printf("MB: pk=%.3f nan=%d  GR=(%.1f, %.1f, %.1f) dB\n", pk, nan,
           d->meter(st,0), d->meter(st,1), d->meter(st,2));
    const bool ok = (!nan && pk > 1e-3 && pk < 20 && d->meter(st,0) < -1.f);
    printf(ok ? "OK: сигнал проходит, полосы сжимают\n" : "FAIL\n");
    d->destroy(st);
    ::operator delete(st, std::align_val_t(16));
    return ok ? 0 : 1;
}
