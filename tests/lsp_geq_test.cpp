// Проверка: lspgeq32 в конвенции движка (processMono) — проходит ли сигнал?
#include "dsp/Kernel.h"
#include "dsp/LspGraphicEq.h"
#include <cmath>
#include <cstdio>
#include <cstring>
using namespace mixg;

int main() {
    const KernelDesc* d = dsp::lspGraphicEqDesc();
    if (!d) { printf("no geq\n"); return 0; }
    alignas(16) unsigned char mem[4096]; std::memset(mem, 0, sizeof(mem));
    void* st = mem;
    if (!d->init(st, 48000)) { printf("init fail\n"); return 1; }
    float v[64]; for (int i = 0; i < d->n_params; ++i) v[i] = d->params[i].def;
    // input/output 0, wet 0, dry -80, gains 0 (def) — пропускать сигнал должен
    d->set(st, v, false);

    static float L[64];
    const double w = 2 * M_PI * 1000 / 48000;
    double pk = 0;
    for (int b = 0; b < 100; ++b) {
        for (int i = 0; i < 64; ++i) L[i] = 0.3f * std::sin(w * (b * 64 + i));
        ScParams sc{};
        d->processMono(st, L, 64, sc);
        if (b > 20) for (int i = 0; i < 64; ++i) pk = std::max(pk, std::fabs((double)L[i]));
    }
    printf("output peak=%.4f  meter=%g  (ожидаем ~0.3, meter ~ -10dB)\n", pk, d->meter(st, 0));
    d->destroy(st);
}
