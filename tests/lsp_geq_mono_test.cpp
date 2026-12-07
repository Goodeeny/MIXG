// Регрессия: mono-путь не должен применять EQ дважды.
// processMono передаёт один буфер как L и R; двойной проход = двойной фильтр
// (и нестабильность у 20 Гц с большим бустом). Проверяем, что усиление на
// частоте пика одной полосы ~ равно заданному (не удвоенному в дБ).
#include "dsp/Kernel.h"
#include "dsp/LspGraphicEq.h"
#include <cmath>
#include <cstdio>
#include <cstring>
using namespace mixg;

int main() {
    const KernelDesc* d = dsp::lspGraphicEqDesc();
    if (!d) { printf("SKIP no lsp\n"); return 0; }
    alignas(16) unsigned char mem[4096]; std::memset(mem, 0, sizeof(mem));
    void* st = mem; d->init(st, 48000);

    float v[64]; for (int i = 0; i < d->n_params; ++i) v[i] = d->params[i].def;
    // band16 ~ 707 Гц на +12 дБ, остальные 0
    v[16] = 12.f;
    for (int b = 0; b < 32; ++b) if (b != 16) v[b] = 0.f;
    d->set(st, v, false);

    // синус на частоте band16 (~707 Гц)
    const double f = 20.0 * std::pow(1000.0, 16.0/31.0);
    const double w = 2*M_PI*f/48000.0;
    const int N = 64; static float buf[N];
    double pk = 0;
    for (int blk = 0; blk < 400; ++blk) {
        for (int i = 0; i < N; ++i) buf[i] = 0.2f * std::sin(w*(blk*N+i));
        ScParams sc{};
        d->processMono(st, buf, N, sc);   // MONO путь (L==R==buf)
        if (blk > 100) for (int i = 0; i < N; ++i) pk = std::max(pk, (double)std::fabs(buf[i]));
    }
    const double db = 20*std::log10(pk/0.2);
    printf("mono gain @ %.0fHz = %.1f dB (ожидаем ~+12, НЕ ~+24)\n", f, db);
    const bool ok = (db > 9.0 && db < 15.0);
    printf(ok ? "OK\n" : "FAIL: двойной фильтр в mono?\n");
    d->destroy(st);
    return ok ? 0 : 1;
}
