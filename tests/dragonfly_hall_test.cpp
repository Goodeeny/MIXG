// Тест всех Dragonfly-ядер: импульс -> есть хвост, стабильно, без NaN.
#include "dsp/Kernel.h"
#include "dsp/DragonflyHall.h"
#include "dsp/DragonflyRoom.h"
#include "dsp/DragonflyEarly.h"
#include "dsp/DragonflyPlate.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <new>
using namespace mixg;

static int testOne(const KernelDesc* d) {
    if (!d) { printf("[?] нет ядра\n"); return 0; }
    void* st = ::operator new(d->state_bytes, std::align_val_t(16));
    std::memset(st, 0, d->state_bytes);
    if (!d->init(st, 48000)) { printf("[%s] init fail\n", d->type); ::operator delete(st, std::align_val_t(16)); return 1; }
    float v[64]; for (int i = 0; i < d->n_params; ++i) v[i] = d->params[i].def;
    d->set(st, v, false);

    const int N = 64; static float L[N], R[N];
    double eSum = 0; float pk = 0; bool nan = false;
    for (int blk = 0; blk < 4000; ++blk) {
        for (int i = 0; i < N; ++i) { int idx = blk*N+i; L[i] = R[i] = (idx == 0 ? 0.5f : 0.0f); }
        ScParams sc{}; d->process(st, L, R, N, sc);
        for (int i = 0; i < N; ++i) { if (!std::isfinite(L[i])) nan = true; pk = std::max(pk, (float)std::fabs(L[i])); eSum += (double)L[i]*L[i]; }
    }
    const bool ok = (!nan && pk < 100.f && eSum > 1e-4);
    printf("[%s] pk=%.3f energy=%.4f nan=%d %s\n", d->type, pk, eSum, nan, ok ? "OK" : "FAIL");
    d->destroy(st);
    ::operator delete(st, std::align_val_t(16));
    return ok ? 0 : 1;
}

int main() {
    int fails = 0;
    fails += testOne(dsp::dfHallDesc());
    fails += testOne(dsp::dfRoomDesc());
    fails += testOne(dsp::dfEarlyDesc());
    fails += testOne(dsp::dfPlateDesc());
    printf(fails ? "FAILED %d\n" : "ALL OK\n", fails);
    return fails ? 1 : 0;
}
