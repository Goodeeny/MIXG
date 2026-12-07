// MIX.G — тесты новых нативных ядер: Reverb, Delay FX (в т.ч. ping-pong),
// AmpForge (гитарная цепочка).
//
// Проверяем поведенческие инварианты (ои не зависят от точной DSP-формулы):
//   * Reverb: импульс порождает затухающий хвост, нет NaN/взрыва, decay
//     влияет на длину хвоста, dry/wet=mix=0 даёт чистый сухой сигнал.
//   * Delay FX: эхо приходит точно через time мс; в ping-pong прыгает в
//     противоположный канал; при высоком feedback остаётся стабильным.
//   * AmpForge: цепочка не взрывается, включается/выключается, компрессор
//     даёт gain reduction при громком входе.
#include "dsp/Reverb.h"
#include "dsp/DelayFx.h"
#include "dsp/AmpForge.h"

#include <cmath>
#include <cstdio>
#include <vector>
#include <new>

using namespace mixg;
using namespace mixg::dsp;

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("FAIL: %s\n", msg); ++failures; } } while (0)

namespace {

constexpr int kBlock = 64;

// Обёртка: state vector (выравнивание по float достаточно — ядра не SSE-требовательны),
// прогон блоками.
struct Harness {
    std::vector<float> st;
    const KernelDesc& d;
    explicit Harness(const KernelDesc& desc) : d(desc) {
        const size_t words = (d.state_bytes + sizeof(float) - 1) / sizeof(float);
        st.assign(words, 0.f);
        d.init(st.data(), 48000);
    }
    ~Harness() { d.destroy(st.data()); }
    void set(const float* v) { d.set(st.data(), v, false); }
    float meter(int i) const { return d.meter ? d.meter(st.data(), i) : 0.f; }
};

// Импульс (L[0]=R[0]=1) → прогон n сэмплов.
void runImpulse(Harness& h, std::vector<float>& L, std::vector<float>& R) {
    L.assign(L.size(), 0.f); R.assign(R.size(), 0.f);
    L[0] = 1.f; R[0] = 1.f;
    const int n = static_cast<int>(L.size());
    for (int off = 0; off + kBlock <= n; off += kBlock) {
        ScParams sc{};
        h.d.process(h.st.data(), L.data() + off, R.data() + off, kBlock, sc);
    }
}

float energy(const std::vector<float>& x, int from, int to) {
    double e = 0;
    for (int i = from; i < to; ++i) e += double(x[i]) * x[i];
    return static_cast<float>(e);
}

bool allFinite(const std::vector<float>& x) {
    for (float v : x) if (!std::isfinite(v)) return false;
    return true;
}

} // namespace

int main() {
    const int sr = 48000;
    const int n  = sr;   // 1 c

    // ---------------- Reverb ----------------
    {
        Harness h(reverbDesc());
        float v[rvparam::kNumParams] = { 0.5f, 2.0f, 0.4f, 0.f, 1.f, 0.6f, 1.f };
        h.set(v);
        std::vector<float> L(n), R(n);
        runImpulse(h, L, R);
        CHECK(allFinite(L) && allFinite(R), "reverb must stay finite");
        float peak = 0;
        for (float x : L) peak = std::max(peak, std::fabs(x));
        CHECK(peak < 10.f, "reverb must not blow up");
        const float early = energy(L, 0, n / 10);
        const float late  = energy(L, n / 2, n);
        std::printf("reverb: peak=%.3f earlyE=%.3e lateE=%.3e\n", peak, early, late);
        CHECK(early > 1e-4f, "reverb must produce output");
        CHECK(late < early, "reverb tail must decay");
        CHECK(late > 0.f, "reverb must have a tail");

        // mix=0 → только сухой (для импульса: всё в 0-м сэмпле, хвоста нет).
        float vDry[rvparam::kNumParams] = { 0.5f, 2.0f, 0.4f, 0.f, 1.f, 0.0f, 1.f };
        Harness hd(reverbDesc());
        hd.set(vDry);
        std::vector<float> Ld(n), Rd(n);
        runImpulse(hd, Ld, Rd);
        const float dryTail = energy(Ld, 100, n);
        CHECK(dryTail < 1e-6f, "reverb mix=0 must be dry (no tail)");
    }

    // ---------------- Delay FX: stereo ----------------
    {
        Harness h(delayFxDesc());
        float v[delayfxparam::kNumParams] = { 100.f, 0.f, 1.f, 0.f, 0.f, 1.f };
        h.set(v);
        std::vector<float> L(n), R(n);
        runImpulse(h, L, R);
        const int dly = static_cast<int>(0.1f * sr);
        float atEcho = 0, elsewhere = 0;
        for (int i = 0; i < n; ++i) {
            if (std::abs(i - dly) <= 1) atEcho = std::max(atEcho, std::fabs(L[i]));
            else elsewhere = std::max(elsewhere, std::fabs(L[i]));
        }
        std::printf("delayfx stereo: echo@100ms=%.3f elsewhere=%.4f\n", atEcho, elsewhere);
        CHECK(atEcho > 0.9f, "delay echo must appear at the configured time");
        CHECK(elsewhere < 0.01f, "delay must be silent elsewhere (fb=0)");
        CHECK(std::fabs(R[dly]) > 0.9f, "delay stereo keeps both channels");
    }

    // ---------------- Delay FX: ping-pong ----------------
    {
        Harness h(delayFxDesc());
        float v[delayfxparam::kNumParams] = { 100.f, 0.f, 1.f, 1.f, 0.f, 1.f };
        h.set(v);
        std::vector<float> L(n), R(n);
        L.assign(n, 0.f); R.assign(n, 0.f);
        L[0] = 1.f;   // импульс ТОЛЬКО в левый
        for (int off = 0; off + kBlock <= n; off += kBlock) {
            ScParams sc{};
            h.d.process(h.st.data(), L.data() + off, R.data() + off, kBlock, sc);
        }
        const int dly = static_cast<int>(0.1f * sr);
        std::printf("delayfx pingpong: L@echo=%.3f R@echo=%.3f\n",
                    std::fabs(L[dly]), std::fabs(R[dly]));
        CHECK(std::fabs(R[dly]) > std::fabs(L[dly]) + 0.5f,
              "ping-pong must bounce L input into R output");
    }

    // ---------------- Delay FX: stability @ high feedback ----------------
    {
        Harness h(delayFxDesc());
        float v[delayfxparam::kNumParams] = { 50.f, 0.95f, 1.f, 1.f, 0.5f, 1.f };
        h.set(v);
        std::vector<float> L(sr * 2), R(sr * 2);
        L.assign(L.size(), 0.f); R.assign(R.size(), 0.f);
        L[0] = 1.f;
        const int nn = static_cast<int>(L.size());
        for (int off = 0; off + kBlock <= nn; off += kBlock) {
            ScParams sc{};
            h.d.process(h.st.data(), L.data() + off, R.data() + off, kBlock, sc);
        }
        CHECK(allFinite(L), "delayfb must stay finite at fb=0.95");
        float peak = 0; for (float x : L) peak = std::max(peak, std::fabs(x));
        std::printf("delayfx stability: peak=%.2f\n", peak);
        CHECK(peak < 20.f, "delay feedback must not run away");
    }

    // ---------------- AmpForge ----------------
    {
        Harness h(ampForgeDesc());
        // Всё выключено кроме amp: сигнал проходит, конечен.
        std::vector<float> v(ampparam::kNumParams, 0.f);
        v[ampparam::kAmpOn] = 1.f;
        h.set(v.data());
        std::vector<float> L(n), R(n);
        for (int i = 0; i < n; ++i) {
            L[i] = 0.2f * std::sin(2.0f * 3.14159265f * 220.f * i / sr);
            R[i] = L[i];
        }
        for (int off = 0; off + kBlock <= n; off += kBlock) {
            ScParams sc{};
            h.d.process(h.st.data(), L.data() + off, R.data() + off, kBlock, sc);
        }
        CHECK(allFinite(L) && allFinite(R), "ampforge must stay finite");
        CHECK(energy(L, 0, n) > 0.f, "ampforge amp path must pass signal");
        std::printf("ampforge: energy=%.3e\n", energy(L, 0, n));

        // Дисторшн клипует громкий вход → ограниченная амплитуда.
        std::vector<float> vd(ampparam::kNumParams, 0.f);
        vd[ampparam::kDistOn] = 1.f;
        vd[ampparam::kDistDrive] = 30.f;
        vd[ampparam::kDistLevel] = 0.f;   // 0 dB
        vd[ampparam::kAmpOn] = 0.f;
        Harness hd(ampForgeDesc());
        hd.set(vd.data());
        std::vector<float> Ld(n), Rd(n);
        for (int i = 0; i < n; ++i) { Ld[i] = 0.9f * std::sin(2.0f*3.14159265f*110.f*i/sr); Rd[i] = Ld[i]; }
        for (int off = 0; off + kBlock <= n; off += kBlock) {
            ScParams sc{};
            hd.d.process(hd.st.data(), Ld.data() + off, Rd.data() + off, kBlock, sc);
        }
        float peak = 0; for (float x : Ld) peak = std::max(peak, std::fabs(x));
        std::printf("ampforge distortion: peak=%.3f (<=1.0)\n", peak);
        CHECK(peak <= 1.001f, "distortion saturation must bound output to ~1");

        // Компрессор: громкий вход → GR > 0.
        std::vector<float> vc(ampparam::kNumParams, 0.f);
        vc[ampparam::kCompOn] = 1.f;
        vc[ampparam::kCompThresh] = -30.f;
        vc[ampparam::kCompRatio] = 10.f;
        vc[ampparam::kAmpOn] = 0.f;
        Harness hc(ampForgeDesc());
        hc.set(vc.data());
        std::vector<float> Lc(n), Rc(n);
        for (int i = 0; i < n; ++i) { Lc[i] = 0.7f * std::sin(2.0f*3.14159265f*150.f*i/sr); Rc[i] = Lc[i]; }
        float maxGr = 0;
        for (int off = 0; off + kBlock <= n; off += kBlock) {
            ScParams sc{};
            hc.d.process(hc.st.data(), Lc.data() + off, Rc.data() + off, kBlock, sc);
            maxGr = std::max(maxGr, hc.meter(ampparam::kMeterGr));
        }
        std::printf("ampforge comp: maxGR=%.2f dB\n", maxGr);
        CHECK(maxGr > 3.f, "ampforge compressor must reduce gain on loud input");
    }

    // Position-сортировка: порядок секций по *_position меняет звук.
    // Gain-стадия (amp volume -24 dB) до vs после booster (dist drive).
    {
        auto runOrder = [&](float ampPos, float distPos) {
            std::vector<float> v(ampparam::kNumParams, 0.f);
            // input_gain=0 dB, amp on, dist on
            v[ampparam::kAmpOn] = 1.f;  v[ampparam::kAmpDrive] = 0.f;
            v[ampparam::kAmpVolume] = -24.f;   // сильно глушит
            v[ampparam::kDistOn] = 1.f; v[ampparam::kDistDrive] = 8.f;
            v[ampparam::kDistLevel] = 0.f;
            v[ampparam::kAmpPosition] = ampPos;
            v[ampparam::kDistPosition] = distPos;
            Harness h(ampForgeDesc()); h.set(v.data());
            std::vector<float> L(kBlock), R(kBlock);
            float peak = 0;
            for (int b = 0; b < 40; ++b) {
                for (int i = 0; i < kBlock; ++i) { L[i] = R[i] = 0.5f*std::sin(2.0f*3.14159265f*200.f*(b*kBlock+i)/sr); }
                ScParams sc{}; h.d.process(h.st.data(), L.data(), R.data(), kBlock, sc);
                for (float x : L) peak = std::max(peak, std::fabs(x));
            }
            return peak;
        };
        // amp перед dist: amp глушит → dist усиливает ТИХИЙ сигнал (малый выход).
        // dist перед amp: dist насыщает → amp глушит уже громкий (другой уровень).
        const float ampFirst = runOrder(0.f, 1.f);
        const float distFirst = runOrder(1.f, 0.f);
        std::printf("ampforge position: ampFirst peak=%.4f distFirst peak=%.4f\n", ampFirst, distFirst);
        CHECK(std::fabs(ampFirst - distFirst) > 0.02f,
              "position order must change the processing result");
    }

    if (failures == 0) std::printf("FX (reverb/delayfx/ampforge): all tests passed\n");
    else std::printf("FX: %d failures\n", failures);
    return failures ? 1 : 0;
}
