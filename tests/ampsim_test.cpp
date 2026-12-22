// MIX.G — тесты новых нативных ядер: ampsim (симулятор усилителя) и
// svtpreamp (басовый преамп Ampeg SVT) — порты AmpBlock/SvtPreampBlock из Bass.G.
#include "dsp/AmpSim.h"
#include "dsp/SvtPreamp.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace mixg;
using namespace mixg::dsp;

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("FAIL: %s\n", msg); ++failures; } } while (0)

namespace {

constexpr int kBlock = 64;
constexpr float kPi = 3.14159265358979f;

struct Harness {
    std::vector<unsigned char> buf;
    const KernelDesc& d;
    float* st = nullptr;
    explicit Harness(const KernelDesc& desc) : d(desc) {
        buf.assign(d.state_bytes + 32, 0);
        st = reinterpret_cast<float*>((reinterpret_cast<uintptr_t>(buf.data()) + 15) & ~static_cast<uintptr_t>(15));
        d.init(st, 48000);
    }
    void set(std::vector<float> v) {
        v.resize(d.n_params, 0.f);
        d.set(st, v.data(), false);
    }
    void run(std::vector<float>& L, std::vector<float>& R) {
        const int n = static_cast<int>(L.size());
        for (int off = 0; off + kBlock <= n; off += kBlock) {
            ScParams sc{};
            d.process(st, L.data() + off, R.data() + off, kBlock, sc);
        }
    }
};

float rmsFrom(const std::vector<float>& x, int from) {
    double s = 0;
    for (size_t i = static_cast<size_t>(from); i < x.size(); ++i) s += double(x[i]) * x[i];
    return static_cast<float>(std::sqrt(s / double(x.size() - static_cast<size_t>(from))));
}

bool finite(const std::vector<float>& x) {
    for (float v : x) if (!std::isfinite(v)) return false;
    return true;
}

} // namespace

int main() {
    const int sr = 48000;
    const int n = sr;   // 1 с

    // ---- Amp Sim: тишина на входе → тишина на выходе, нет NaN ----
    {
        Harness h(ampSimDesc());
        float v[ampsimparam::kNumParams];
        for (int i = 0; i < ampsimparam::kNumParams; ++i) v[i] = ampSimDesc().params[i].def;
        h.set(std::vector<float>(v, v + ampsimparam::kNumParams));
        std::vector<float> L(n, 0.f), R(n, 0.f);
        h.run(L, R);
        float pk = 0.f;
        for (float x : L) pk = std::max(pk, std::fabs(x));
        CHECK(finite(L) && finite(R), "ampsim: finite on silence");
        CHECK(pk < 1e-6f, "ampsim: silence in → silence out");
    }

    // ---- Amp Sim: голос, драйв и лампа дают сигнал; level предсказуем ----
    {
        Harness h(ampSimDesc());
        std::vector<float> v(ampsimparam::kNumParams, 0.f);
        v[ampsimparam::kDry] = -80.f; v[ampsimparam::kWet] = 0.f;
        v[ampsimparam::kAmpType] = 0.f; v[ampsimparam::kDrive] = 8.f;
        v[ampsimparam::kVolume] = 0.f; v[ampsimparam::kValve] = 0.f;
        h.set(v);
        std::vector<float> L(n), R(n);
        for (int i = 0; i < n; ++i) { L[i] = R[i] = 0.1f * std::sin(2.f * kPi * 100.f * i / sr); }
        h.run(L, R);
        const float r = rmsFrom(L, n / 2);
        std::printf("ampsim Modern drive8 100Hz: rms %.4f\n", r);
        CHECK(finite(L) && r > 0.03f && r < 0.5f, "ampsim: reasonable output on sine");
        // Тип голоса Bass Clean + drive 0: уровень близок к входному (±тембр).
        v[ampsimparam::kAmpType] = 4.f; v[ampsimparam::kDrive] = 0.f;
        h.set(v);
        std::vector<float> L2(n), R2(n);
        for (int i = 0; i < n; ++i) L2[i] = R2[i] = 0.1f * std::sin(2.f * kPi * 100.f * i / sr);
        h.run(L2, R2);
        const float r2 = rmsFrom(L2, n / 2);
        std::printf("ampsim BassClean drive0 100Hz: rms %.4f (in rms %.4f)\n", r2, 0.1f / std::sqrt(2.f));
        CHECK(finite(L2) && r2 > 0.02f && r2 < 0.3f, "ampsim: clean voice keeps signal");
    }

    // ---- Amp Sim: табличная лампа (12AX7) работает и не взрывается на драйве ----
    {
        Harness h(ampSimDesc());
        std::vector<float> v(ampsimparam::kNumParams, 0.f);
        v[ampsimparam::kDry] = -80.f; v[ampsimparam::kWet] = 0.f;
        v[ampsimparam::kAmpType] = 0.f; v[ampsimparam::kDrive] = 30.f;
        v[ampsimparam::kVolume] = 0.f; v[ampsimparam::kValve] = 1.f;
        h.set(v);
        std::vector<float> L(n), R(n);
        for (int i = 0; i < n; ++i) { L[i] = R[i] = 0.3f * std::sin(2.f * kPi * 100.f * i / sr); }
        h.run(L, R);
        float pk = 0.f;
        for (float x : L) pk = std::max(pk, std::fabs(x));
        std::printf("ampsim valve 12AX7 drive30: peak %.3f\n", pk);
        CHECK(finite(L), "ampsim: finite with valve table");
        CHECK(pk > 0.01f && pk < 20.f, "ampsim: valve output in sane range");
    }

    // ---- Amp Sim: вход и выход каналов независимы (стереоглубина) ----
    {
        Harness h(ampSimDesc());
        std::vector<float> v(ampsimparam::kNumParams, 0.f);
        v[ampsimparam::kDry] = -80.f; v[ampsimparam::kWet] = 0.f;
        v[ampsimparam::kDrive] = 12.f;
        h.set(v);
        std::vector<float> L(n), R(n);
        for (int i = 0; i < n; ++i) { L[i] = 0.2f * std::sin(2.f * kPi * 200.f * i / sr); R[i] = 0.f; }
        h.run(L, R);
        float pkR = 0.f;
        for (float x : R) pkR = std::max(pkR, std::fabs(x));
        std::printf("ampsim L-only input: R peak %.6f\n", pkR);
        CHECK(pkR < 1e-6f, "ampsim: silent channel stays silent (no L/R leak)");
    }

    // ---- SVT Preamp: тон-стек и ламповый каскад ----
    {
        Harness h(svtPreampDesc());
        std::vector<float> v(svtparam::kNumParams, 0.f);
        v[svtparam::kDry] = -80.f; v[svtparam::kWet] = 0.f;
        v[svtparam::kDrive] = 0.3f;
        h.set(v);
        std::vector<float> L(n), R(n);
        for (int i = 0; i < n; ++i) { L[i] = R[i] = 0.3f * std::sin(2.f * kPi * 100.f * i / sr); }
        h.run(L, R);
        const float r = rmsFrom(L, n / 2);
        std::printf("svt default 100Hz: rms %.4f\n", r);
        CHECK(finite(L) && finite(R), "svt: finite");
        CHECK(r > 0.01f, "svt: produces output");
        // Тон-стек реагирует на ручку Treble (ВЧ-шум: +18 vs -18 дБ).
        auto noiseRms = [&](float trebleDb) {
            Harness hh(svtPreampDesc());
            std::vector<float> vv(svtparam::kNumParams, 0.f);
            vv[svtparam::kDry] = -80.f; vv[svtparam::kWet] = 0.f;
            vv[svtparam::kDrive] = 0.f;
            vv[svtparam::kTreble] = trebleDb;
            hh.set(vv);
            std::vector<float> a(n), b(n);
            unsigned seed = 12345u;
            for (int i = 0; i < n; ++i) {
                seed = seed * 1103515245u + 12345u;
                const float x = (static_cast<float>((seed >> 8) & 0xffff) / 32768.f - 1.f) * 0.1f;
                a[i] = b[i] = x;
            }
            hh.run(a, b);
            return rmsFrom(a, n / 2);
        };
        const float rLo = noiseRms(-18.f), rHi = noiseRms(18.f);
        std::printf("svt treble -18 → %.4f, +18 → %.4f\n", rLo, rHi);
        CHECK(rHi > rLo * 1.1f, "svt: treble must boost highs");
    }

    // ---- SVT Preamp: тишина на входе → тишина на выходе ----
    {
        Harness h(svtPreampDesc());
        std::vector<float> v(svtparam::kNumParams, 0.f);
        v[svtparam::kDry] = -80.f; v[svtparam::kWet] = 0.f;
        v[svtparam::kMidFreq] = 1.f; v[svtparam::kDrive] = 0.3f;
        h.set(v);
        std::vector<float> L(n, 0.f), R(n, 0.f);
        h.run(L, R);
        float pk = 0.f;
        for (float x : L) pk = std::max(pk, std::fabs(x));
        CHECK(finite(L) && pk < 1e-6f, "svt: silence in → silence out");
    }

    // ---- Amp Sim / SVT: dry/wet — dry=-80 (только wet), dry=wet=0 (сумма),
    //      dry=0/wet=-80 (только сухой, без обработки) ----
    {
        auto runRms = [&](const KernelDesc& d, int iDry, int iWet, int iDrive, float dryDb, float wetDb, float drive) {
            Harness h(d);
            std::vector<float> v(d.n_params, 0.f);
            v[iDry] = dryDb; v[iWet] = wetDb; v[iDrive] = drive;
            h.set(v);
            std::vector<float> L(n), R(n);
            for (int i = 0; i < n; ++i) L[i] = R[i] = 0.1f * std::sin(2.f * kPi * 100.f * i / sr);
            h.run(L, R);
            return rmsFrom(L, n / 2);
        };
        const float inRms = 0.1f / std::sqrt(2.f);
        // Amp Sim: dry=-80 → только wet (drive 12 даёт выход заметно отличный от входа)
        const float amWet = runRms(ampSimDesc(), ampsimparam::kDry, ampsimparam::kWet, ampsimparam::kDrive, -80.f, 0.f, 12.f);
        const float amDry = runRms(ampSimDesc(), ampsimparam::kDry, ampsimparam::kWet, ampsimparam::kDrive, 0.f, -80.f, 12.f);
        const float amBoth = runRms(ampSimDesc(), ampsimparam::kDry, ampsimparam::kWet, ampsimparam::kDrive, 0.f, 0.f, 12.f);
        std::printf("ampsim dry/wet: wet %.4f dry %.4f both %.4f (in %.4f)\n", amWet, amDry, amBoth, inRms);
        CHECK(fabs(amDry - inRms) < 0.005f, "ampsim: dry only = input signal");
        CHECK(amBoth > amWet * 1.05f, "ampsim: dry+wet sums branches");
        // SVT: dry=0,wet=-80 → только сухой
        const float svDry = runRms(svtPreampDesc(), svtparam::kDry, svtparam::kWet, svtparam::kDrive, 0.f, -80.f, 0.3f);
        CHECK(fabs(svDry - inRms) < 0.005f, "svt: dry only = input signal");
    }

    if (failures == 0) std::printf("AmpSim/SvtPreamp: all tests passed\n");
    else std::printf("AmpSim/SvtPreamp: %d failures\n", failures);
    return failures ? 1 : 0;
}
