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

    // ---- Сайдчейн: тихий основной сигнал, ГРОМКИЙ ключ -> полосы сжимают ----
    auto runSc = [&](bool scOn) -> float {
        void* s2 = ::operator new(d->state_bytes, std::align_val_t(16));
        std::memset(s2, 0, d->state_bytes);
        d->init(s2, 48000);
        float v2[64]; for (int i = 0; i < d->n_params; ++i) v2[i] = d->params[i].def;
        for (int b = 0; b < 3; ++b) { v2[dsp::lspmbparam::band(b,0)] = -40.f; v2[dsp::lspmbparam::band(b,1)] = 10.f; }
        v2[dsp::lspmbparam::kSidechain] = scOn ? 1.f : 0.f;
        d->set(s2, v2, false);
        static float kk[N];
        for (int blk = 0; blk < 800; ++blk) {
            for (int i = 0; i < N; ++i) {
                const int idx = blk*N+i;
                // основной — тихий (0.05 * тон 1кГц); ключ — громкий многотон
                L[i] = R[i] = 0.05f*std::sin(2*M_PI*1000*idx/48000.0);
                kk[i] = 0.6f*std::sin(2*M_PI*100*idx/48000.0) + 0.6f*std::sin(2*M_PI*1000*idx/48000.0) + 0.6f*std::sin(2*M_PI*8000*idx/48000.0);
            }
            ScParams sc{};
            if (scOn) { sc.active = true; sc.buffer = kk; sc.frames = N; sc.keyGain = 1.f; }
            d->process(s2, L, R, N, sc);
        }
        const float grMid = d->meter(s2, 1);
        d->destroy(s2);
        ::operator delete(s2, std::align_val_t(16));
        return grMid;
    };
    const float grOff = runSc(false), grOn = runSc(true);
    printf("SCMB: grOff(mid)=%.1f grOn(mid)=%.1f dB\n", grOff, grOn);
    // Выкл: тихий сигнал сжимается слабо; Вкл: громкий ключ — заметно сильнее.
    // Требуем именно ОТНОСИТЕЛЬНОГО различия (ключ ≫ сигнал).
    const bool scOk = (grOn < grOff - 8.f);
    printf(scOk ? "OK: сайдчейн срабатывает по ключу\n" : "FAIL: сайдчейн\n");
    return (ok && scOk) ? 0 : 1;
}
