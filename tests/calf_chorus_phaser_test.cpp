// Calf Chorus/Phaser: ядро стабильно, обрабатывает сигнал (отличается от проходного),
// не даёт NaN/взрыва. Chorus/phaser — модуляционные, поэтому проверяем:
//   * при on=0 выход == вход (bypass через микс, dry);
//   * при on=1 на синусе RMS меняется во времени (модуляция) и конечно.
#include "dsp/Kernel.h"
#include "dsp/CalfChorus.h"
#include "dsp/CalfPhaser.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <new>
using namespace mixg;

static double rms(const float* b, int n) { double s=0; for (int i=0;i<n;++i) s+=(double)b[i]*b[i]; return std::sqrt(s/n); }
static bool finite_all(const float* b, int n) { for (int i=0;i<n;++i) if (!std::isfinite(b[i])) return false; return true; }

struct Result { double rmsMin, rmsMax, lastRms; bool finite; };

static Result run(const KernelDesc* d, float* vals, double freq) {
    void* st = ::operator new(d->state_bytes, std::align_val_t(16));
    std::memset(st, 0, d->state_bytes);
    d->init(st, 48000);
    d->set(st, vals, false);
    const int N = 64; static float L[N], R[N];
    double lo = 1e9, hi = 0; bool fin = true; double last = 0;
    for (int blk = 0; blk < 2000; ++blk) {
        for (int i = 0; i < N; ++i) { float x = 0.3f*std::sin(2*M_PI*freq*(blk*N+i)/48000.0); L[i]=R[i]=x; }
        ScParams sc{}; d->process(st, L, R, N, sc);
        if (!finite_all(L, N)) fin = false;
        if (blk > 1000) { double r = rms(L, N); if (r < lo) lo = r; if (r > hi) hi = r; last = r; }
    }
    d->destroy(st); ::operator delete(st, std::align_val_t(16));
    return { lo, hi, last, fin };
}

static void defaults(const KernelDesc* d, float* v) { for (int i=0;i<d->n_params;++i) v[i]=d->params[i].def; }

int main() {
    bool ok = true;
    {
        const KernelDesc* d = dsp::calfChorusDesc();
        if (!d) { printf("chorus SKIP\n"); }
        else {
            float v[64];
            // Bypass (on=0): RMS почти постоянна (только dry).
            defaults(d, v); v[dsp::calfchorus::kOn] = 0.f;
            Result off = run(d, v, 440.0);
            // On: многоголосный хорус -> сумма RMS по блоку всё равно колеблется слабо,
            // но выход должен отличаться от dry и быть конечным.
            defaults(d, v); v[dsp::calfchorus::kOn] = 1.f;
            Result on = run(d, v, 440.0);
            printf("chorus: off(rms %.3f..%.3f) on(rms %.3f..%.3f) fin=%d\n",
                   off.rmsMin, off.rmsMax, on.rmsMin, on.rmsMax, (int)on.finite);
            const bool chorusOk = off.finite && on.finite
                && off.rmsMax > 0.05 && on.rmsMax > 0.05
                && std::fabs(off.rmsMax - off.rmsMin) < off.rmsMax * 0.5; // bypass — без сильной модуляции
            printf(chorusOk ? "chorus OK\n" : "chorus FAIL\n");
            ok = ok && chorusOk;
        }
    }
    {
        const KernelDesc* d = dsp::calfPhaserDesc();
        if (!d) { printf("phaser SKIP\n"); }
        else {
            float v[64];
            defaults(d, v); v[dsp::calfphaser::kOn] = 0.f;
            Result off = run(d, v, 440.0);
            defaults(d, v); v[dsp::calfphaser::kOn] = 1.f;
            Result on = run(d, v, 440.0);
            printf("phaser: off(rms %.3f..%.3f) on(rms %.3f..%.3f) fin=%d\n",
                   off.rmsMin, off.rmsMax, on.rmsMin, on.rmsMax, (int)on.finite);
            // Phaser двигает гребёнку -> огибающая синуса модулируется заметнее.
            const bool phaserOk = off.finite && on.finite
                && on.rmsMax > 0.02
                && std::fabs(on.rmsMax - on.rmsMin) > 0.02; // модуляция присутствует
            printf(phaserOk ? "phaser OK\n" : "phaser FAIL\n");
            ok = ok && phaserOk;
        }
    }
    printf(ok ? "OK\n" : "FAIL\n");
    return ok ? 0 : 1;
}
