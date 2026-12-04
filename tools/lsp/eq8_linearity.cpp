// Проверка: при ненулевом gain искажает ЛИ ФИЛЬТР (в изоляции от мастера).
// Сравниваем выход EQ8 с идеальным синусом через регрессию:
// если остаток (невязка) содержит гармоники или шум — фильтр нелинеен.
//
// Вход держим МАЛЫМ (0.05), чтобы исключить любой клиппинг в принципе.
//
// Аргументы:
//   eq8_linearity [band] [dyn] [lsp]
//     band — номер статической полосы (0..7), по умолчанию 3
//     dyn  — 1: включить динамическую полосу (по умолчанию 0)
//     lsp  — 1: не создавать LSP-объекты (скалярный путь EQ), по умолчанию
//            равно значению макроса MIXG_HAVE_LSP_DSP
#include "dsp/EQ8.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace mixg;
using namespace mixg::dsp;

int main(int argc, char** argv) {
    const int  band  = argc > 1 ? std::atoi(argv[1]) : 3;
    const bool dyn   = argc > 2 ? std::atoi(argv[2]) != 0 : false;
#ifdef MIXG_HAVE_LSP_DSP
    const bool useLsp = argc > 3 ? std::atoi(argv[3]) != 0 : true;
#else
    const bool useLsp = false;
#endif

    const int N = 64;
    const double w = 2 * M_PI * 1000.0 / 48000.0;

    auto run = [&](float gainDb) {
        std::vector<float> st(eq8Desc().state_bytes, 0.0f);
        eq8Desc().init(st.data(), 48000);
        float v[eq8param::kNumParams];
        for (int i = 0; i < eq8param::kNumParams; ++i) v[i] = eq8Desc().params[i].def;

        v[band * eq8param::kStride + eq8param::kFreq] = 1000.0f;
        v[band * eq8param::kStride + eq8param::kGain] = gainDb;
        v[band * eq8param::kStride + eq8param::kQ]    = 1.0f;

        if (dyn) {
            const int b = eq8param::kDynBase;
            v[b + eq8param::kDGain]    = 12.0f;
            v[b + eq8param::kDQ]       = 1.0f;
            v[b + eq8param::kDEnabled] = 1.0f;
            v[b + eq8param::kDThr]     = -30.0f;
            v[b + eq8param::kDRatio]   = 4.0f;
            v[b + eq8param::kDRange]   = 24.0f;
        }
        eq8Desc().set(st.data(), v, false);

        std::vector<float> L(N), R(N);
        ScParams sc{};

        // Собираем выход после прогрева вместе с идеальной опорой.
        std::vector<double> out;
        double ph = 0.0;
        for (int blk = 0; blk < 900; ++blk) {
            for (int i = 0; i < N; ++i) {
                L[i] = (float)(0.05 * std::sin(ph));
                ph += w;
                R[i] = L[i];
            }
            eq8Desc().process(st.data(), L.data(), R.data(), N, sc);
            if (blk > 700) {
                for (int i = 0; i < N; ++i) out.push_back(L[i]);
            }
        }

        // Подгоняем A*sin + B*cos: это «идеальный линейный» отклик.
        const double start = ph - (double)out.size() * w;
        double ph2 = start;
        double ss = 0, cc = 0, sc2 = 0, so = 0, co = 0;
        for (double o : out) {
            const double s = std::sin(ph2), c = std::cos(ph2);
            ss += s * s; cc += c * c; sc2 += s * c;
            so += o * s; co += o * c;
            ph2 += w;
        }
        // МНК 2x2
        const double det = ss * cc - sc2 * sc2;
        const double A = (so * cc - co * sc2) / det;
        const double B = (co * ss - so * sc2) / det;

        ph2 = start;
        double err2 = 0, sig2 = 0, peak = 0;
        for (double o : out) {
            const double model = A * std::sin(ph2) + B * std::cos(ph2);
            const double e = o - model;
            err2 += e * e; sig2 += model * model;
            if (std::fabs(o) > peak) peak = std::fabs(o);
            ph2 += w;
        }
        const double amp = std::sqrt(A * A + B * B);
        const double thdDb = 10 * std::log10(err2 > 0 ? err2 / (sig2 > 0 ? sig2 : 1) : 1e-30);
        std::printf("gain %+5.1f dB: амплитуда %.4f (x%.2f), нелинейность %.1f dB, пик %.4f\n",
                    gainDb, amp, amp / 0.05, thdDb, peak);
        return thdDb;
    };

    std::printf("вход 0.05, 1 кГц, Q=1 (клиппинг исключён по уровню); "
                "полоса %d, dyn=%d, lsp=%d\n", band, (int)dyn, (int)useLsp);
    for (float g : {0.0f, 6.0f, 12.0f, -6.0f, -12.0f}) run(g);
    return 0;
}
