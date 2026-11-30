// MIX.G — проверка компрессора: прозрачность ниже порога, точный GR выше
// порога, soft-knee, makeup, sidechain, hold.
//
// ВАЖНО: исходный сигнал держим отдельно (original). Иначе компрессор
// смотрит на уже сжатый выход и «убегает»: GR растёт с каждым блоком.
#include "dsp/Compressor.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace mixg;
using namespace mixg::dsp;

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("FAIL: %s\n", msg); ++failures; } } while (0)

static void setup(std::vector<float>& st, float thr, float ratio, float atk, float rel,
                  float makeup, float knee, float hold) {
    st.assign(compDesc().state_bytes, 0.0f);
    compDesc().init(st.data(), 48000);
    float v[compparam::kNumParams] = { thr, ratio, atk, rel, makeup, knee, hold };
    compDesc().set(st.data(), v, false);
}

static float rmsDb(const std::vector<float>& b, int from, int to) {
    double s = 0;
    for (int i = from; i < to; ++i) s += double(b[i]) * b[i];
    const double n = double(to - from);
    return 20.0 * std::log10(std::sqrt(s / n) + 1e-20);
}

// Прогоняем эталонный сигнал блоками по 64, каждый раз подавая ИСХОДНЫЙ
// сигнал. Возвращает последний GR, а выход накапливает в out.
static float runBlocks(std::vector<float>& st, const std::vector<float>& src,
                       std::vector<float>* out = nullptr,
                       const std::vector<float>* key = nullptr) {
    const int block = 64;
    const int n = static_cast<int>(src.size());
    std::vector<float> L(block), R(block);
    float gr = 0.f;
    for (int off = 0; off + block <= n; off += block) {
        for (int i = 0; i < block; ++i) { L[i] = src[off + i]; R[i] = src[off + i]; }
        ScParams sc{};
        if (key) {
            sc.buffer = key->data() + off;
            sc.frames = block;
            sc.active = true;
        }
        compDesc().process(st.data(), L.data(), R.data(), block, sc);
        gr = compDesc().meter(st.data(), compparam::kMeterGr);
        if (out) for (int i = 0; i < block; ++i) (*out)[off + i] = L[i];
    }
    return gr;
}

static std::vector<float> sine(float peak, float freq, int n) {
    std::vector<float> v(n);
    for (int i = 0; i < n; ++i) v[i] = peak * std::sin(2.0f * 3.14159265f * freq * i / 48000.0f);
    return v;
}

int main() {
    const int n = 48000;

    // 1) Ниже порога — сигнал проходит без изменений.
    {
        std::vector<float> st;
        setup(st, -20.f, 4.f, 5.f, 80.f, 0.f, 6.f, 0.f);
        auto src = sine(0.05f, 440.f, n);   // ~-26 дБ
        std::vector<float> out(n);
        const float gr = runBlocks(st, src, &out);
        float maxErr = 0.f;
        for (int i = n - 4096; i < n; ++i) maxErr = std::max(maxErr, std::fabs(out[i] - src[i]));
        std::printf("comp below thr: maxErr %.2e GR %.3f dB\n", maxErr, gr);
        CHECK(maxErr < 1e-5f, "below threshold must pass signal");
        CHECK(gr < 0.1f, "below threshold must not reduce");
    }

    // 2) Выше порога: GR = over × (1 − 1/ratio), knee = 0.
    //    Пик 0.5 → -6.02 дБ, over = 13.98, slope 0.75 → 10.48 дБ.
    {
        std::vector<float> st;
        setup(st, -20.f, 4.f, 0.5f, 50.f, 0.f, 0.f, 0.f);
        auto src = sine(0.5f, 440.f, n);
        const float gr = runBlocks(st, src);
        std::printf("comp above thr: GR %.2f dB (expect ~10.48)\n", gr);
        CHECK(std::fabs(gr - 10.48f) < 0.5f, "GR must follow the ratio law");
    }

    // 3) Soft knee: пик 0.2 → -13.98 дБ, over = 6.02, knee 12 → x = 12.02,
    //    GR = 144.5/24*0.75 ≈ 4.52 дБ.
    {
        std::vector<float> st;
        setup(st, -20.f, 4.f, 0.5f, 50.f, 0.f, 12.f, 0.f);
        auto src = sine(0.2f, 440.f, n);   // -13.98 дБ
        const float gr = runBlocks(st, src);
        std::printf("comp soft knee: GR %.2f dB (expect ~4.52)\n", gr);
        CHECK(std::fabs(gr - 4.52f) < 0.5f, "soft knee must follow quadratic curve");
    }

    // 4) Makeup поднимает выход: GR 10.48 − 6 = -4.48 дБ к уровню.
    {
        std::vector<float> st;
        setup(st, -20.f, 4.f, 0.5f, 50.f, 6.f, 0.f, 0.f);
        auto src = sine(0.5f, 440.f, n);
        std::vector<float> out(n);
        runBlocks(st, src, &out);
        const float inDb  = rmsDb(src, n - 8192, n);
        const float outDb = rmsDb(out, n - 8192, n);
        const float delta = outDb - inDb;
        std::printf("comp makeup: level change %.2f dB (expect ~-4.48)\n", delta);
        CHECK(std::fabs(delta + 4.48f) < 0.4f, "makeup must add gain on top of GR");
    }

    // 5) Sidechain: тихий ключ → нет компрессии на громком сигнале.
    {
        std::vector<float> st;
        setup(st, -20.f, 4.f, 0.5f, 50.f, 0.f, 0.f, 0.f);
        auto src = std::vector<float>(n, 0.5f);
        auto key = std::vector<float>(n, 0.0001f);
        const float gr = runBlocks(st, src, nullptr, &key);
        std::printf("comp sidechain: GR %.3f dB (expect ~0)\n", gr);
        CHECK(gr < 0.1f, "sidechain must ignore main signal");
    }

    // 6) Hold держит GR после спада сигнала.
    //    25 мс громко, затем 10 мс тишины; сравниваем GR при hold=0 и hold=200 мс.
    {
        const int loud = 1200;   // 25 мс
        const int quiet = 480;   // 10 мс
        auto measure = [&](float holdMs) {
            std::vector<float> st;
            setup(st, -20.f, 4.f, 0.5f, 5.f, 0.f, 0.f, holdMs);
            auto src = sine(0.5f, 440.f, n);
            std::vector<float> L(64), R(64);
            // фаза 1: громко (25 мс)
            for (int off = 0; off + 64 <= loud; off += 64) {
                for (int i = 0; i < 64; ++i) { L[i] = src[off + i]; R[i] = L[i]; }
                ScParams sc{};
                compDesc().process(st.data(), L.data(), R.data(), 64, sc);
            }
            // фаза 2: тишина (10 мс)
            for (int off = 0; off + 64 <= quiet; off += 64) {
                for (int i = 0; i < 64; ++i) { L[i] = 0.f; R[i] = 0.f; }
                ScParams sc{};
                compDesc().process(st.data(), L.data(), R.data(), 64, sc);
            }
            return compDesc().meter(st.data(), compparam::kMeterGr);
        };
        const float grNo = measure(0.f);
        const float grHold = measure(200.f);
        std::printf("comp hold: GR no-hold %.2f dB, with-hold %.2f dB\n", grNo, grHold);
        CHECK(grHold > grNo + 2.f, "hold must keep GR longer");
    }

    if (failures == 0) std::printf("Compressor: all tests passed\n");
    else std::printf("Compressor: %d failures\n", failures);
    return failures ? 1 : 0;
}
