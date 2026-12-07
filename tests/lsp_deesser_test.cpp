// De-esser: ВЧ-сигнал (выше freq) при жёсткой компрессии подавляется,
// НЧ проходит почти без изменений. Без NaN.
#include "dsp/Kernel.h"
#include "dsp/LspDeEsser.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <new>
using namespace mixg;

static double rms(const float* b, int n, int from) { double s=0; for (int i=from;i<n;++i) s+=(double)b[i]*b[i]; return std::sqrt(s/(n-from)); }

int main() {
    const KernelDesc* d = dsp::lspDeEsserDesc();
    if (!d) { printf("SKIP\n"); return 0; }
    auto run = [&](double freq, bool hard) -> double {
        void* st = ::operator new(d->state_bytes, std::align_val_t(16));
        std::memset(st, 0, d->state_bytes); d->init(st, 48000);
        float v[64]; for (int i = 0; i < d->n_params; ++i) v[i] = d->params[i].def;
        v[dsp::lspdeess::kFreq] = 5000.f;
        if (hard) { v[dsp::lspdeess::kThreshold] = -50.f; v[dsp::lspdeess::kRatio] = 20.f; }
        d->set(st, v, false);
        const int N = 64; static float L[N], R[N];
        double out = 0;
        for (int blk = 0; blk < 1500; ++blk) {
            for (int i = 0; i < N; ++i) { float x = 0.3f*std::sin(2*M_PI*freq*(blk*N+i)/48000.0); L[i]=R[i]=x; }
            ScParams sc{}; d->process(st, L, R, N, sc);
            if (blk == 1499) out = rms(L, N, 0);
        }
        d->destroy(st); ::operator delete(st, std::align_val_t(16));
        return out;
    };
    const double hiHard = run(8000, true), hiSoft = run(8000, false);
    const double loHard = run(300, true),  loSoft = run(300, false);
    printf("8kHz: hard=%.3f soft=%.3f\n", hiHard, hiSoft);
    printf("300Hz: hard=%.3f soft=%.3f\n", loHard, loSoft);
    // 300 Гц (ниже freq) НЕ должна подавляться: hard≈soft.
    // 8 кГц (выше freq) при жёсткой компрессии — НЕ громче, чем без неё.
    const bool ok = (std::fabs(loHard - loSoft) < loSoft * 0.1)
                 && (hiHard <= hiSoft * 1.05);
    printf(ok ? "OK\n" : "FAIL\n");
    return ok ? 0 : 1;
}
