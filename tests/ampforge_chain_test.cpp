// AmpForge Chain: ядро инициализируется, пропускает сигнал (Amp+Screamer по
// умолчанию), без NaN/взрыва. Проверяем также, что загрузка несуществующего
// IR/NAM не роняет и возвращает false.
#include "dsp/Kernel.h"
#include "dsp/AmpForgeChain.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <new>
using namespace mixg;

int main(int argc, char** argv) {
    const KernelDesc* d = dsp::ampForgeChainDesc();
    if (!d) { printf("SKIP no ampforge\n"); return 0; }
    printf("params=%d meters=%d\n", (int)d->n_params, (int)d->n_meters);
    if (d->n_params < 100) { printf("FAIL: expected ~129 params\n"); return 1; }

    void* st = ::operator new(d->state_bytes, std::align_val_t(16));
    std::memset(st, 0, d->state_bytes);
    if (!d->init(st, 48000)) { printf("init fail\n"); return 1; }
    float v[256]; for (int i = 0; i < d->n_params; ++i) v[i] = d->params[i].def;
    d->set(st, v, false);

    const int N = 64; static float L[N], R[N];
    double pk = 0; bool nan = false;
    for (int blk = 0; blk < 400; ++blk) {
        for (int i = 0; i < N; ++i) {
            const int idx = blk*N+i;
            float x = 0.3f*std::sin(2*M_PI*220.0*idx/48000.0);
            L[i] = R[i] = x;
        }
        ScParams sc{}; d->process(st, L, R, N, sc);
        if (blk > 100) for (int i = 0; i < N; ++i) {
            if (!std::isfinite(L[i])) nan = true;
            pk = std::max(pk, (double)std::fabs(L[i]));
        }
    }
    const float inLvl = d->meter ? d->meter(st, 0) : -120.f;
    printf("out pk=%.3f nan=%d inputLevel=%.1f dB\n", pk, nan, inLvl);

    // Загрузка несуществующих файлов — false, без краша.
    bool irBad = d->loadFile ? d->loadFile(st, dsp::kAmpForgeIR, "/nonexistent/ir.wav") : false;
    bool namBad = d->loadFile ? d->loadFile(st, dsp::kAmpForgeNam, "/nonexistent/m.nam") : false;
    printf("load bad ir=%d nam=%d (ожидаем 0/0)\n", (int)irBad, (int)namBad);

    // Загрузка реального IR (если передан путь в argv[1]).
    bool irOk = true;
    if (argc > 1 && d->loadFile) {
        irOk = d->loadFile(st, dsp::kAmpForgeIR, argv[1]);
        printf("load real IR '%s' -> %d\n", argv[1], (int)irOk);
    }

    d->reset(st);
    if (d->destroy) d->destroy(st);
    ::operator delete(st, std::align_val_t(16));

    const bool ok = (!nan && pk > 1e-3 && pk < 20 && inLvl > -80 && inLvl < 0 && !irBad && !namBad && irOk);
    printf(ok ? "OK\n" : "FAIL\n");
    return ok ? 0 : 1;
}
