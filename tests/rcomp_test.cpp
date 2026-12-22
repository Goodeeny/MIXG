// MIX.G — проверка ядра R_COMPRESSOR (native-компрессор rcomp).
//
// Ожидаемые значения посчитаны независимо по формулам кривой.
#include "dsp/RComp.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace mixg;
using namespace mixg::dsp;

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("FAIL: %s\n", msg); ++failures; } } while (0)

namespace {
constexpr int SR = 48000;
constexpr int B  = 64;

struct Ctx {
    std::vector<float> st;
    Ctx() { st.assign((rcompDesc().state_bytes + sizeof(float) - 1) / sizeof(float), 0.0f);
            rcompDesc().init(st.data(), SR); }
    ~Ctx() { rcompDesc().destroy(st.data()); }
    void set(float thr, float ratio, float atk = 3.f, float rel = 100.f, float knee = 0.f,
             float rms = 5.f, float pre = 0.f, float dry = -150.f, float wet = 0.f,
             float legacy = 0.25f, float makeup = 0.f, float lim = 1.f) {
        float v[rcompparam::kNumParams];
        for (int i = 0; i < rcompparam::kNumParams; ++i) v[i] = rcompDesc().params[i].def;
        v[rcompparam::kThreshold] = thr; v[rcompparam::kRatio] = ratio;
        v[rcompparam::kAttack] = atk;    v[rcompparam::kRelease] = rel;
        v[rcompparam::kKnee] = knee;     v[rcompparam::kRmsSize] = rms;
        v[rcompparam::kPreComp] = pre;   v[rcompparam::kDry] = dry;
        v[rcompparam::kWet] = wet;       v[rcompparam::kLegacy] = legacy;
        v[rcompparam::kMakeup] = makeup; v[rcompparam::kLimiter] = lim;
        rcompDesc().set(st.data(), v, false);
    }
    // Прогон синуса амплитуды amp (Гц = 440): возвращает пик хвоста (последние 100 мс).
    float runSine(float amp, int samples = SR, const float* key = nullptr, float keyAmp = 0.f) {
        std::vector<float> L(B), R(B);
        float tail = 0.f;
        for (int off = 0; off + B <= samples; off += B) {
            for (int i = 0; i < B; ++i) {
                const float s = amp * std::sin(2.0f * 3.14159265f * 440.0f * (off + i) / SR);
                L[i] = R[i] = s;
            }
            ScParams sc{};
            std::vector<float> kb;
            if (key || keyAmp > 0.f) {
                kb.resize(B);
                for (int i = 0; i < B; ++i) kb[i] = keyAmp;
                sc.buffer = key ? key + off : kb.data();
                sc.frames = B;
                sc.active = true;
            }
            rcompDesc().process(st.data(), L.data(), R.data(), B, sc);
            if (off + B + SR / 10 > samples)
                for (int i = 0; i < B; ++i) tail = std::max(tail, std::fabs(L[i]));
        }
        return tail;
    }
    float meter(int m) { return rcompDesc().meter(st.data(), m); }
    int   latency()    { return rcompDesc().latency(st.data()); }
};
} // namespace

int main() {
    // 1) Базовая кривая: sine 0.5 (-6 дБ), T=-20 дБ, R=4, без колена.
    //    Детектор — RMS (5 мс): RMS синуса 0.5 = 0.35355 (-9.03 дБ).
    //    above knee: out = in * (T/x)^(1-1/R) = 0.5 * (0.1/0.35355)^0.75 = 0.1900.
    {
        Ctx c; c.set(-20.f, 4.f);
        const float tail = c.runSine(0.5f);
        CHECK(std::fabs(tail - 0.1900f) < 0.002f, "baseline: RMS detector -> tail ~0.190");
        CHECK(c.meter(rcompparam::kMeterGr) > 5.f, "baseline: GR > 5 dB");
        CHECK(c.meter(rcompparam::kMeterIn) > -7.f && c.meter(rcompparam::kMeterIn) < -5.f,
              "baseline: IN meter ~ -6 dB");
    }

    // 2) Ratio = 1 — прозрачно.
    {
        Ctx c; c.set(-20.f, 1.f);
        const float tail = c.runSine(0.5f);
        CHECK(std::fabs(tail - 0.5f) < 0.01f, "ratio 1 -> no compression");
    }

    // 3) Ниже порога — прозрачно.
    {
        Ctx c; c.set(-10.f, 4.f);
        const float tail = c.runSine(0.05f);   // -26 дБ RMS < -10 дБ
        CHECK(std::fabs(tail - 0.05f) < 0.005f, "below threshold -> transparent");
    }

    // 4) Колено: DC 0.15 при T=-20, knee=6, R=4 — внутри колена.
    //    classic: g = (1 + t*(k-1))^(-slope); weird: g = k^(-t*slope).
    {
        auto dcOut = [](float legacy) {
            Ctx c; c.set(-20.f, 4.f, 0.1f, 1000.f, 6.f, 1.f, 0.f, -150.f, 0.f, legacy);
            float out = 0.f;
            for (int n = 0; n < SR / 10; n += B) {
                std::vector<float> L(B, 0.15f), R(B, 0.15f);   // свежий блок (in-place)
                ScParams sc{};
                rcompDesc().process(c.st.data(), L.data(), R.data(), B, sc);
                out = L[B - 1];
            }
            return out;
        };
        const float T = 0.1f, k = std::pow(10.f, 6.f / 20.f), slope = 1.f - 0.25f;
        const float t = (0.15f - T) / (T * k - T);
        const float expClassic = 0.15f * std::pow(1.f + t * (std::min(k, 16.f) - 1.f), -slope);
        const float expWeird   = 0.15f * std::pow(std::min(k, 16.f), -t * slope);
        CHECK(std::fabs(dcOut(0.25f) - expClassic) < 1e-3f, "knee classic matches formula");
        CHECK(std::fabs(dcOut(0.0f)  - expWeird)   < 1e-3f, "knee weird matches formula");
    }

    // 5) Dry/Wet: dry=-150,wet=-6 → ×0.5; dry=0,wet=0 → сумма (in*gain + in).
    {
        Ctx a; a.set(-20.f, 4.f, 3.f, 100.f, 0.f, 5.f, 0.f, -150.f, -6.f);
        const float ta = a.runSine(0.5f);
        CHECK(std::fabs(ta - 0.0950f) < 0.002f, "wet -6 dB halves output");
        Ctx b; b.set(-20.f, 4.f, 3.f, 100.f, 0.f, 5.f, 0.f, 0.f, 0.f);
        const float tb = b.runSine(0.5f);
        CHECK(std::fabs(tb - (0.5f + 0.1900f)) < 0.005f, "dry+wet parallel sum");
    }

    // 6) Pre-comp (look-ahead): задержка пути = pre_comp_ms * sr, а аудио
    //    реально сдвигается на столько же (импульс на выходе — на preSamples позже).
    {
        const int pre = 10;
        Ctx c; c.set(-20.f, 4.f, 3.f, 100.f, 0.f, 5.f, static_cast<float>(pre));
        const int lat = static_cast<int>(pre * 0.001f * SR + 0.5f);
        CHECK(c.latency() == lat, "pre-comp latency = pre_comp_ms * sr");
        // Тихий импульс (ниже порога, без GR): на выходе он должен прийти на lat позже.
        Ctx d; d.set(24.f, 4.f, 3.f, 100.f, 0.f, 5.f, static_cast<float>(pre));
        std::vector<float> L(lat + B + 4, 0.0f), R(lat + B + 4, 0.0f);
        L[0] = 0.25f; R[0] = 0.25f;
        for (int off = 0; off + B <= static_cast<int>(L.size()); off += B) {
            ScParams sc{};
            rcompDesc().process(d.st.data(), L.data() + off, R.data() + off, B, sc);
        }
        int firstNz = -1;
        for (int i = 0; i < static_cast<int>(L.size()); ++i)
            if (std::fabs(L[i]) > 1e-6f) { firstNz = i; break; }
        CHECK(firstNz == lat, "pre-comp delays the audio path by latency() samples");
    }

    // 7) Внешний ключ (сайдчейн): тихий сигнал, громкий ключ → сжатие сильнее.
    {
        Ctx k; k.set(-20.f, 4.f);
        const float tail = k.runSine(0.1f, SR, nullptr, 0.7f);
        CHECK(k.meter(rcompparam::kMeterSc) > -4.f, "external key meter sees key level");
        CHECK(tail < 0.1f * 0.5f, "external key compresses target");
    }

    // 8) Ключ OFF (keyOff): SC-метр — тишина, как у comp.
    {
        Ctx c; c.set(-20.f, 4.f);
        std::vector<float> L(B, 0.25f), R(B, 0.25f);
        ScParams sc{}; sc.keyOff = true;
        for (int n = 0; n < 20; ++n)
            rcompDesc().process(c.st.data(), L.data(), R.data(), B, sc);
        CHECK(c.meter(rcompparam::kMeterSc) < -100.f, "keyOff -> SC meter silence");
    }

    // 9) Auto makeup: возвращает громкость (makeup = 1/gain).
    {
        Ctx c; c.set(-20.f, 4.f);
        float v[rcompparam::kNumParams];
        for (int i = 0; i < rcompparam::kNumParams; ++i) v[i] = rcompDesc().params[i].def;
        v[rcompparam::kThreshold] = -20.f; v[rcompparam::kRatio] = 4.f;
        v[rcompparam::kRmsSize] = 5.f; v[rcompparam::kDry] = -150.f;
        v[rcompparam::kAutoMakeup] = 1.f;
        rcompDesc().set(c.st.data(), v, false);
        const float tail = c.runSine(0.5f);
        CHECK(tail > 0.4f && tail <= 0.55f, "auto makeup restores level");
    }

    // 10) Лимитер: при makeup > 0 и {limiter on} выход прижат к ±1.
    {
        Ctx c; c.set(-20.f, 4.f, 3.f, 100.f, 0.f, 5.f, 0.f, -150.f, 0.f, 0.25f, 24.f, 1.f);
        const float tail = c.runSine(0.5f);
        CHECK(tail <= 1.0001f, "limiter clamps to 1.0");
    }

    // 11) Смена rms_size на лету (fast-path): окно пересобирается без
    //     мусора (lazy reset) — после окна выход = steady-state.
    {
        Ctx c; c.set(-20.f, 4.f, 3.f, 100.f, 0.f, 5.f);
        c.runSine(0.5f, SR / 4);              // разогрев на окне 5 мс
        // Меняем rms_size на 50 мс через set (как делает fast-path на RT).
        float v[rcompparam::kNumParams];
        for (int i = 0; i < rcompparam::kNumParams; ++i) v[i] = rcompDesc().params[i].def;
        v[rcompparam::kThreshold] = -20.f; v[rcompparam::kRatio] = 4.f;
        v[rcompparam::kAttack] = 3.f; v[rcompparam::kRelease] = 100.f;
        v[rcompparam::kKnee] = 0.f; v[rcompparam::kRmsSize] = 50.f;
        v[rcompparam::kDry] = -150.f; v[rcompparam::kWet] = 0.f;
        rcompDesc().set(c.st.data(), v, false);
        // Даём окну 50 мс набраться + выход на steady-state.
        const float tail = c.runSine(0.5f, SR / 2);
        // Окно 50 мс (2400 сэмплов) = 22 целых периода 440 Гц → RMS ровно 0.5/√2.
        // x=0.35355 > T=0.1: g=(T/x)^0.75=0.3880 → out=0.5*0.3880=0.1940.
        CHECK(std::fabs(tail - 0.1940f) < 0.003f, "rms_size change on the fly: steady-state after window");
    }

    if (failures == 0) std::printf("R_COMPRESSOR: all tests passed\n");
    else std::printf("R_COMPRESSOR: %d failures\n", failures);
    return failures ? 1 : 0;
}
