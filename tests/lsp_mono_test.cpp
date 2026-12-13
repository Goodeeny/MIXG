// Моно-путь Gate/Comp/Limiter: makeup/output гейн не должен применяться
// дважды (раньше R=buf читал уже записанный L → двойной dry/wet-mix).
#include "dsp/Kernel.h"
#include "dsp/LspComp.h"
#include "dsp/LspGate.h"
#include "dsp/LspLimiter.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <vector>
using namespace mixg;

struct Case { const char* type; const KernelDesc* desc; int gainIdx; float gainDb; };

int main() {
    Case cases[] = {
        { "lspcomp",    dsp::lspCompDesc(),    7, 6.0f },   // makeup
        { "lspgate",    dsp::lspGateDesc(),    8, 6.0f },   // makeup
        { "lsplimiter", dsp::lspLimiterDesc(), 9, 6.0f },   // output_gain
    };
    int fails = 0;
    for (auto& c : cases) {
        if (!c.desc) { printf("[%s] нет ядра (LSP выкл)\n", c.type); continue; }
        // State LSP-ядер БОЛЬШЕ 4096 байт (hist/curveIn/curveOut 512‑float), поэтому
        // берём реальный размер state_bytes из дескриптора с выравниванием 16.
        std::vector<unsigned char> mem(c.desc->state_bytes + 16);
        void* st = reinterpret_cast<void*>(
            (reinterpret_cast<uintptr_t>(mem.data()) + 15u) & ~uintptr_t(15u));
        std::memset(st, 0, c.desc->state_bytes);
        c.desc->init(st, 48000);
        std::vector<float> v(c.desc->n_params);
        for (int i = 0; i < c.desc->n_params; ++i) v[i] = c.desc->params[i].def;
        v[c.gainIdx] = c.gainDb;
        // чтобы динамики не было: у компрессора/гейта порог по умолчанию;
        // сигнал тихий (0.05) — гейт открыт (thr -24), компрессор не давит.
        c.desc->set(st, v.data(), false);

        const int N = 64; float mono[N];
        const double w = 2*M_PI*1000/48000;
        const float amp = (std::strcmp(c.type, "lspgate") == 0) ? 0.5f : 0.05f;  // гейт открыть
        double pk = 0;
        for (int blk = 0; blk < 800; ++blk) {
            for (int i = 0; i < N; ++i) mono[i] = amp*std::sin(w*(blk*N+i));
            ScParams sc{}; c.desc->processMono(st, mono, N, sc);
            if (blk > 500) for (int i = 0; i < N; ++i) pk = std::max(pk, (double)std::fabs(mono[i]));
        }
        double db = 20*std::log10(pk/amp);
        const bool ok = std::fabs(db - c.gainDb) < 2.0;
        printf("[%s] mono gain = %.1f dB (ожидаем ~%.1f, НЕ %.1f) %s\n",
               c.type, db, c.gainDb, 2*c.gainDb, ok?"OK":"FAIL");
        if (!ok) ++fails;
        c.desc->destroy(st);
    }
    return fails ? 1 : 0;
}
