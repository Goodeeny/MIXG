// Проверка: изменяет ли EQ8-ЦЕПОЧКА из 8 полос сигнал не так, как ожидается.
//
// Ставим ОДНУ полосу в +gain, остальные оставляем в 0. Замер:
//   1) амплитуда и фаза выхода (МНК-подгонка);
//   2) нелинейность (остаток подгонки);
//   3) ОДНОВРЕМЕННО несколько частот пробника — 60…8000 Гц, чтобы увидеть
//      АЧХ и «странности по низам», о которых говорил оператор.
//
// Аргументы:
//   eq8_sweep [band] [gain_db] [lsp] [type]
//     band   — номер полосы 0..7 (по умолчанию 3 = 1 кГц)
//     gain   — усиление полосы в дБ (по умолчанию +12)
//     lsp    — 1: LSP-путь, 0: скалярный (по умолчанию — как собрано)
//     type   — тип полосы 0..6 (по умолчанию 0 = peak)
#include "dsp/EQ8.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace mixg;
using namespace mixg::dsp;

namespace {
const int N = 64;

// МНК-подгонка A*sin + B*cos к уже собранному вектору; возвращает amp и phase.
struct Fit { double amp, phase, residDb; };

Fit fit(const std::vector<double>& y, double w, double phStart, double ref) {
    double ph = phStart;
    double ss = 0, cc = 0, scc = 0, so = 0, co = 0;
    for (double o : y) {
        const double s = std::sin(ph), c = std::cos(ph);
        ss += s * s; cc += c * c; scc += s * c;
        so += o * s; co += o * c;
        ph += w;
    }
    const double det = ss * cc - scc * scc;
    const double A = (so * cc - co * scc) / det;
    const double B = (co * ss - so * scc) / det;

    ph = phStart;
    double err2 = 0, sig2 = 0;
    for (double o : y) {
        const double model = A * std::sin(ph) + B * std::cos(ph);
        const double e = o - model;
        err2 += e * e; sig2 += model * model;
        ph += w;
    }
    Fit f;
    f.amp     = std::sqrt(A * A + B * B);
    f.phase   = -std::atan2(B, A);      // сдвиг фазы выхода относительно sin(wt)
    f.residDb = (sig2 > 0 && err2 > 0) ? 10 * std::log10(err2 / sig2) : -999;
    (void)ref;
    return f;
}
} // namespace

int main(int argc, char** argv) {
    const int   band    = argc > 1 ? std::atoi(argv[1]) : 3;
    const float gainDb  = argc > 2 ? (float)std::atof(argv[2]) : 12.0f;
#ifdef MIXG_HAVE_LSP_DSP
    const int   useLsp  = argc > 3 ? std::atoi(argv[3]) : 1;
#else
    const int   useLsp  = 0;
#endif
    const int   type    = argc > 4 ? std::atoi(argv[4]) : 0;

    std::vector<float> st(eq8Desc().state_bytes, 0.0f);
    eq8Desc().init(st.data(), 48000);
    float v[eq8param::kNumParams];
    for (int i = 0; i < eq8param::kNumParams; ++i) v[i] = eq8Desc().params[i].def;

    const float bandFreq = v[band * eq8param::kStride + eq8param::kFreq];
    v[band * eq8param::kStride + eq8param::kGain] = gainDb;
    v[band * eq8param::kStride + eq8param::kType] = (float)type;
    eq8Desc().set(st.data(), v, false);

    std::printf("полоса %d (f=%.0f Гц), gain %+.1f дБ, type=%d, lsp=%d\n",
                band, bandFreq, gainDb, type, useLsp);
    std::printf("  %7s  %8s  %8s  %8s\n", "Hz", "ампл.", "дБ", "фаза°");
    std::printf("  %7s  %8s  %8s  %8s\n", "", "", "(отн. 0)", "нелин.");

    for (double f : {60.0, 100.0, 250.0, 1000.0, 4000.0, 8000.0}) {
        const double w = 2 * M_PI * f / 48000.0;
        double ph = 0.0;
        std::vector<double> out;
        std::vector<float> L(N), R(N);
        ScParams sc{};
        for (int blk = 0; blk < 900; ++blk) {
            for (int i = 0; i < N; ++i) {
                L[i] = (float)(0.05 * std::sin(ph));
                ph += w;
                R[i] = L[i];
            }
            eq8Desc().process(st.data(), L.data(), R.data(), N, sc);
            if (blk > 700) for (int i = 0; i < N; ++i) out.push_back(L[i]);
        }
        const double start = ph - (double)out.size() * w;
        Fit f2 = fit(out, w, start, 0.05);
        const double db = 20 * std::log10(f2.amp / 0.05);
        std::printf("  %7.0f  %8.4f  %+8.2f  %8.1f  (%6.1f dB)\n",
                    f, f2.amp, db, f2.phase * 180.0 / M_PI, f2.residDb);
    }
    return 0;
}
