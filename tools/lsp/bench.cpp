// MIX.G — сравнительный бенчмарк: собственный EQ8-биквад против lsp-dsp-lib.
//
// Цель — честно ответить на вопрос «нужна ли внешняя SIMD-библиотека».
// Считаем ОДИН и тот же сценарий двумя путями:
//
//   A. как сейчас: 8 каскадных полос (Form II direct), L и R по отдельности,
//      ровно та арифметика, что в src/dsp/EQ8.cpp::Biquad::runL/runR;
//   B. lsp_dsp_biquad_process_x1 — та же каскадная схема, но SIMD-код LSP
//    (SSE/AVX/AVX2/FMA3 выбирается в рантайме), по вызову на полосу.
//   C. опционально lsp biquad x2 — два независимых биквада одновременно
//      (L/R разными фильтрами). Для EQ это НЕ наш случай (полосы каскадны),
//      поэтому включено только для справки: --x2.
//
// Запуск: ./bench_lsp [channels] [bands] [frames] [--reps=N] [--x2]
//
// Печатает us/кадр для каждого варианта и агрегированную цифру для
// 24 каналов × 8 полос × стерео (то есть то, что реально делает EQ8 на сцене).
//
// Лицензия: lsp-dsp-lib — LGPL-3.0; здесь только бенчмарк, не продукт.
//
#define LSP_DSP_LIB_USE_C_IFACE
// Плоский C-интерфейс (типы lsp_dsp_*, функции lsp_dsp_*). init() в заголовке
// объявлен только как C++-символ lsp::dsp::init(), поэтому берём C-символ
// lsp_dsp_init напрямую — он экспортирован библиотекой.

extern "C" {
#include <lsp-plug.in/dsp/dsp.h>
}

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {

// --- A: наш текущий код, копия из EQ8.cpp (специально без изменений) ---
struct Biquad {
    float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    float z1L = 0, z2L = 0, z1R = 0, z2R = 0;

    inline float runL(float x) noexcept {
        const float y = b0 * x + z1L;
        z1L = b1 * x - a1 * y + z2L;
        z2L = b2 * x - a2 * y;
        return y;
    }
    inline float runR(float x) noexcept {
        const float y = b0 * x + z1R;
        z1R = b1 * x - a1 * y + z2R;
        z2R = b2 * x - a2 * y;
        return y;
    }
};

} // namespace

int main(int argc, char** argv) {
    const int nCh    = argc > 1 ? std::atoi(argv[1]) : 24;
    const int nBands = argc > 2 ? std::atoi(argv[2]) : 8;
    const int frames = argc > 3 ? std::atoi(argv[3]) : 64;
    int reps = 20000;
    bool useX2 = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strncmp(argv[i], "--reps=", 7) == 0) reps = std::atoi(argv[i] + 7);
        if (std::strcmp(argv[i], "--x2") == 0) useX2 = true;
    }

    lsp_dsp_init();
    lsp_dsp_context_t ctx;
    lsp_dsp_start(&ctx);

    // --- коэффициенты: 8 реалистичных полос (взято у LSP же из их unit-тестов,
    //     просто характерные значения; для бенчмарка важна не АЧХ, а работа) ---
    std::vector<LSP_DSP_LIB_TYPE(biquad_x1_t)> f1(static_cast<size_t>(nBands));
    std::vector<Biquad> mine(static_cast<size_t>(nBands));
    for (int b = 0; b < nBands; ++b) {
        const float k = 0.15f + 0.09f * static_cast<float>(b % 5);
        auto& d = f1[static_cast<size_t>(b)];
        d.b0 = 1.0f; d.b1 = -1.6f + k; d.b2 = 0.7f - 0.05f * k;
        d.a1 = -1.2f + 0.1f * k; d.a2 = 0.32f + 0.02f * k; d.p0 = d.p1 = d.p2 = 0.f;
        mine[static_cast<size_t>(b)].b0 = d.b0;
        mine[static_cast<size_t>(b)].b1 = d.b1;
        mine[static_cast<size_t>(b)].b2 = d.b2;
        mine[static_cast<size_t>(b)].a1 = d.a1;
        mine[static_cast<size_t>(b)].a2 = d.a2;
    }
    std::vector<LSP_DSP_LIB_TYPE(biquad_x2_t)> f2(static_cast<size_t>(nBands));
    for (int b = 0; b < nBands; ++b) {
        auto& d = f2[static_cast<size_t>(b)];
        for (int k = 0; k < 2; ++k) {
            d.b0[k] = f1[static_cast<size_t>(b)].b0;
            d.b1[k] = f1[static_cast<size_t>(b)].b1;
            d.b2[k] = f1[static_cast<size_t>(b)].b2;
            d.a1[k] = f1[static_cast<size_t>(b)].a1;
            d.a2[k] = f1[static_cast<size_t>(b)].a2;
            d.p[k]  = 0.f;
        }
    }

    // Буферы: отдельно L и R на канал, выровнены как требует LSP.
    std::vector<std::vector<float>> L(static_cast<size_t>(nCh)),
                                    R(static_cast<size_t>(nCh)),
                                    tmp(static_cast<size_t>(nCh));
    for (int c = 0; c < nCh; ++c) {
        L[static_cast<size_t>(c)].resize(static_cast<size_t>(frames));
        R[static_cast<size_t>(c)].resize(static_cast<size_t>(frames));
        tmp[static_cast<size_t>(c)].resize(static_cast<size_t>(frames));
        for (int i = 0; i < frames; ++i) {
            L[static_cast<size_t>(c)][static_cast<size_t>(i)] = 0.2f * std::sin(0.01f * (i + c));
            R[static_cast<size_t>(c)][static_cast<size_t>(i)] = 0.2f * std::cos(0.013f * (i + c));
        }
    }
    // Память фильтров для LSP (4 сэмпла на биквад, по 2 на канал).
    std::vector<std::vector<float>> mem1(static_cast<size_t>(nCh)),
                                     mem2(static_cast<size_t>(nCh));
    for (int c = 0; c < nCh; ++c) {
        mem1[static_cast<size_t>(c)].assign(static_cast<size_t>(4 * nBands), 0.f);
        mem2[static_cast<size_t>(c)].assign(static_cast<size_t>(8 * nBands), 0.f);
    }

    using clk = std::chrono::steady_clock;

    auto bench = [&](const char* name, auto&& fn) -> double {
        for (int b = 0; b < 200; ++b) fn();  // прогрев
        double total = 0;
        for (int b = 0; b < reps; ++b) {
            const auto t0 = clk::now();
            fn();
            const auto t1 = clk::now();
            total += std::chrono::duration<double, std::micro>(t1 - t0).count();
        }
        const double avg = total / reps;
        std::printf("  %-34s %8.2f us/block  %7.1f ns/sample/ch\n",
                    name, avg, avg * 1000.0 / (frames * nCh));
        return avg;
    };

    // A: наш EQ8.
    const double a = bench("A. EQ8 (наш, L/R врозь)", [&] {
        for (int c = 0; c < nCh; ++c) {
            float* l = L[static_cast<size_t>(c)].data();
            float* r = R[static_cast<size_t>(c)].data();
            for (int b = 0; b < nBands; ++b) {
                Biquad& bq = mine[static_cast<size_t>(b)];
                for (int i = 0; i < frames; ++i) {
                    l[i] = bq.runL(l[i]);
                    r[i] = bq.runR(r[i]);
                }
            }
        }
    });

    // B: LSP x1 — каскад полос, L и R отдельными проходами.
    const double b = bench("B. lsp biquad_x1 (L/R врозь)", [&] {
        for (int c = 0; c < nCh; ++c) {
            float* l = L[static_cast<size_t>(c)].data();
            float* r = R[static_cast<size_t>(c)].data();
            float* m = mem1[static_cast<size_t>(c)].data();
            for (int k = 0; k < nBands; ++k) {
                const size_t off = static_cast<size_t>(k) * 4;
                lsp_dsp_biquad_process_x1(l, l, m + off, static_cast<size_t>(frames),
                                          &f1[static_cast<size_t>(k)]);
                lsp_dsp_biquad_process_x1(r, r, m + 4 * static_cast<size_t>(nBands) + off,
                                          static_cast<size_t>(frames), &f1[static_cast<size_t>(k)]);
            }
        }
    });

    std::printf("\n  EQ8-like (24 ch, 8 bands, stereo, 64 frames):\n");
    const double a_eq8 = bench("A. EQ8  (эталон, наш код)", [&] {
        // 24 канала × 8 полос × L+R, из уже подготовленных буферов.
        for (int pass = 0; pass < 1; ++pass) {
            for (int c = 0; c < 24; ++c) {
                float* l = L[static_cast<size_t>(c)].data();
                float* r = R[static_cast<size_t>(c)].data();
                for (int k = 0; k < 8; ++k) {
                    Biquad& bq = mine[static_cast<size_t>(k)];
                    for (int i = 0; i < frames; ++i) {
                        l[i] = bq.runL(l[i]);
                        r[i] = bq.runR(r[i]);
                    }
                }
            }
        }
    });
    const double b_eq8 = bench("B. lsp x1 (эталон, SIMD LSP)", [&] {
        for (int c = 0; c < 24; ++c) {
            float* l = L[static_cast<size_t>(c)].data();
            float* r = R[static_cast<size_t>(c)].data();
            float* m = mem1[static_cast<size_t>(c)].data();
            for (int k = 0; k < 8; ++k) {
                const size_t off = static_cast<size_t>(k) * 4;
                lsp_dsp_biquad_process_x1(l, l, m + off, static_cast<size_t>(frames),
                                          &f1[static_cast<size_t>(k)]);
                lsp_dsp_biquad_process_x1(r, r, m + 32 + off, static_cast<size_t>(frames),
                                          &f1[static_cast<size_t>(k)]);
            }
        }
    });

    if (useX2) {
        // C: справочно — два независимых биквада в одном SIMD-проходе.
        // Применимо к L/R-одноимённой обработке разными фильтрами, НЕ к каскаду.
        std::printf("\n  Справочно (не наш случай — L/R разными фильтрами):\n");
        (void)bench("C. lsp biquad_x2 (2 фильтра/проход)", [&] {
            for (int c = 0; c < nCh; ++c) {
                float* l = L[static_cast<size_t>(c)].data();
                float* r = R[static_cast<size_t>(c)].data();
                float* m = mem2[static_cast<size_t>(c)].data();
                for (int k = 0; k < nBands; ++k) {
                    const size_t off = static_cast<size_t>(k) * 8;
                    lsp_dsp_biquad_process_x2(l, l, m + off, static_cast<size_t>(frames),
                                              &f2[static_cast<size_t>(k)]);
                    lsp_dsp_biquad_process_x2(r, r, m + 8 * static_cast<size_t>(nBands) + off,
                                              static_cast<size_t>(frames), &f2[static_cast<size_t>(k)]);
                }
            }
        });
    }

    std::printf("\n=== %d ch, %d bands, %d frames ===\n", nCh, nBands, frames);
    std::printf("  A (EQ8)      : %8.2f us/block\n", a);
    std::printf("  B (lsp x1)   : %8.2f us/block   -> %.2fx %s\n", b,
                a > b ? a / b : b / a, a > b ? "быстрее" : "медленнее");
    std::printf("  EQ8-like 24ch/8band: A %.1f us vs B %.1f us  (ratio %.2f, %s)\n",
                a_eq8, b_eq8, a_eq8 / b_eq8, a_eq8 > b_eq8 ? "LSP быстрее" : "наш код не хуже");

    lsp_dsp_finish(&ctx);
    return 0;
}
