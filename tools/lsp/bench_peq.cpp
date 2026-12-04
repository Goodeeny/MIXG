// MIX.G — бенчмарк «наш EQ8 против LSP PEQ (IIR)» на одинаковом сценарии.
//
// LSP PEQ в режиме IIR = FilterBank::process (lsp-plugins-dsp-units) →
// цепочка biquad_process_x{N} поверх lsp-dsp-lib. То есть замеряется ТОТ ЖЕ
// DSP-путь, которым работает настоящее LSP-плагин «Parametric Equalizer»
// (без FIR/FFT/oversampling/GUI-обвязки), но в нашей системе:
// 24 канала × 8 полос, стерео, блок 64.
//
// Запуск: ./bench_peq [channels] [bands] [frames] [--reps=N]
//
// Печатает ns/сэмпл/канал и us/блок, чтобы сравнивать напрямую с
// tools/lsp/bench.cpp пунктом «A. EQ8 (наш)».
#define LSP_DSP_LIB_USE_C_IFACE
extern "C" {
#include <lsp-plug.in/dsp/dsp.h>
}

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

namespace {

// Копия из src/dsp/EQ8.cpp — не трогать без изменения там.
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

// Выровненный блок под вызовы biquad_process_x{16..1}: x16 требует 64 байта.
// Внутри — массив biquad_x1_t, который reinterpret_cast'ится под нужный x{N}.
struct Bank {
    LSP_DSP_LIB_TYPE(biquad_x1_t)* v = nullptr;
    void* raw = nullptr;
    size_t n = 0;

    explicit Bank(size_t count) : n(count) {
        const size_t bytes = ((count * sizeof(*v) + 63) / 64) * 64;
        raw = std::aligned_alloc(64, bytes);
        if (!raw) std::abort();
        std::memset(raw, 0, bytes);
        v = static_cast<LSP_DSP_LIB_TYPE(biquad_x1_t)*>(raw);
    }
    ~Bank() { std::free(raw); }
    Bank(const Bank&) = delete;
    Bank& operator=(const Bank&) = delete;
};

} // namespace

int main(int argc, char** argv) {
    const int nCh    = argc > 1 ? std::atoi(argv[1]) : 24;
    const int nBands = argc > 2 ? std::atoi(argv[2]) : 8;
    const int frames = argc > 3 ? std::atoi(argv[3]) : 64;
    int reps = 20000;
    for (int i = 1; i < argc; ++i)
        if (std::strncmp(argv[i], "--reps=", 7) == 0) reps = std::atoi(argv[i] + 7);

    lsp_dsp_init();
    lsp_dsp_context_t ctx;
    lsp_dsp_start(&ctx);

    Bank bank(static_cast<size_t>(nBands));
    std::vector<Biquad> mine(static_cast<size_t>(nBands));
    for (int b = 0; b < nBands; ++b) {
        const float k = 0.15f + 0.09f * static_cast<float>(b % 5);
        auto& d = bank.v[static_cast<size_t>(b)];
        d.b0 = 1.0f; d.b1 = -1.6f + k; d.b2 = 0.7f - 0.05f * k;
        d.a1 = -1.2f + 0.1f * k; d.a2 = 0.32f + 0.02f * k;
        d.p0 = d.p1 = d.p2 = 0.f;
        Biquad& m = mine[static_cast<size_t>(b)];
        m.b0 = d.b0; m.b1 = d.b1; m.b2 = d.b2; m.a1 = d.a1; m.a2 = d.a2;
    }

    // Как FilterBank: vMemory на каждый биквад = 4 float, последовательно.
    // ВАЖНО: x8/x16 требуют выравнивания d на 32/64 байта (см. static.h).
    // std::vector<float> даёт только 16, поэтому выделяем 64-байтный блок.
    struct MemBlock {
        float* p = nullptr;
        size_t cap = 0;
        size_t bytes = 0;
        explicit MemBlock(size_t n) {
            cap = n;
            bytes = ((n * sizeof(float) + 63) / 64) * 64;
            p = static_cast<float*>(std::aligned_alloc(64, bytes));
            if (!p) std::abort();
            std::memset(p, 0, bytes);
        }
        ~MemBlock() { std::free(p); }
        MemBlock(const MemBlock&) = delete;
        MemBlock& operator=(const MemBlock&) = delete;
    };
    std::vector<std::unique_ptr<MemBlock>> memBlocks;
    memBlocks.reserve(static_cast<size_t>(nCh));
    std::vector<std::vector<float>> L(static_cast<size_t>(nCh)), R(static_cast<size_t>(nCh));
    for (int c = 0; c < nCh; ++c) {
        // Как FilterBank::init: 32 float на банк, банков = filters/16 + 4.
        const size_t banks = static_cast<size_t>(nBands) / 16 + 4;
        memBlocks.emplace_back(std::make_unique<MemBlock>(32 * banks));
        L[static_cast<size_t>(c)].resize(static_cast<size_t>(frames));
        R[static_cast<size_t>(c)].resize(static_cast<size_t>(frames));
        for (int i = 0; i < frames; ++i) {
            L[static_cast<size_t>(c)][static_cast<size_t>(i)] = 0.2f * std::sin(0.01f * (i + c));
            R[static_cast<size_t>(c)][static_cast<size_t>(i)] = 0.2f * std::cos(0.013f * (i + c));
        }
    }

    using clk = std::chrono::steady_clock;
    auto bench = [&](auto&& fn) -> double {
        for (int b = 0; b < 200; ++b) fn();
        double total = 0;
        for (int b = 0; b < reps; ++b) {
            const auto t0 = clk::now();
            fn();
            const auto t1 = clk::now();
            total += std::chrono::duration<double, std::micro>(t1 - t0).count();
        }
        return total / reps;
    };

    // A. Наш EQ8: каскад полос, L/R по отдельности.
    const double a = bench([&] {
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

    // B. LSP PEQ/IIR: FilterBank::process — каскад x{N} по полосам.
    const double b = bench([&] {
        for (int c = 0; c < nCh; ++c) {
            float* l = L[static_cast<size_t>(c)].data();
            float* r = R[static_cast<size_t>(c)].data();
            float* m = memBlocks[static_cast<size_t>(c)]->p;
            int items = nBands;
            size_t fb = 0;
            auto f = bank.v;
            while (items >= 16) {
                auto* fp = reinterpret_cast<const LSP_DSP_LIB_TYPE(biquad_x16_t)*>(f + fb);
                lsp_dsp_biquad_process_x16(l, l, m, frames, fp);
                lsp_dsp_biquad_process_x16(r, r, m + 64, frames, fp);
                m += 64; fb += 1; items -= 16;
            }
            if (items & 8) {
                auto* fp = reinterpret_cast<const LSP_DSP_LIB_TYPE(biquad_x8_t)*>(f + fb);
                lsp_dsp_biquad_process_x8(l, l, m, frames, fp);
                lsp_dsp_biquad_process_x8(r, r, m + 32, frames, fp);
                m += 32; fb += 1;
            }
            if (items & 4) {
                auto* fp = reinterpret_cast<const LSP_DSP_LIB_TYPE(biquad_x4_t)*>(f + fb);
                lsp_dsp_biquad_process_x4(l, l, m, frames, fp);
                lsp_dsp_biquad_process_x4(r, r, m + 16, frames, fp);
                m += 16; fb += 1;
            }
            if (items & 2) {
                auto* fp = reinterpret_cast<const LSP_DSP_LIB_TYPE(biquad_x2_t)*>(f + fb);
                lsp_dsp_biquad_process_x2(l, l, m, frames, fp);
                lsp_dsp_biquad_process_x2(r, r, m + 8, frames, fp);
                m += 8; fb += 1;
            }
            if (items & 1) {
                lsp_dsp_biquad_process_x1(l, l, m, frames, f + fb);
                lsp_dsp_biquad_process_x1(r, r, m + 4, frames, f + fb);
            }
        }
    });

    const double nsA = a * 1000.0 / (frames * nCh);
    const double nsB = b * 1000.0 / (frames * nCh);
    std::printf("=== %d ch, %d bands, %d frames ===\n", nCh, nBands, frames);
    std::printf("  A. EQ8 (наш, скаляр)   %8.2f us/block  %6.1f ns/sample/ch\n", a, nsA);
    std::printf("  B. LSP PEQ/IIR (SIMD)  %8.2f us/block  %6.1f ns/sample/ch\n", b, nsB);
    std::printf("  -> LSP быстрее в %.2fx\n", nsA / nsB);
    std::printf("  -> доля бюджета 64fr (1.33 ms): %.2f%% -> %.2f%%\n",
                100.0 * a / 1333.33, 100.0 * b / 1333.33);

    lsp_dsp_finish(&ctx);
    return 0;
}
