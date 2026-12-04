// MIX.G — замер динамической полосы: наш скалярный детектор против LSP
// (Sidechain + Compressor + DynamicFilters).
//
// Сценарий — как в живом миксе: bell на 2 кГц +6 дБ, динамика по огибающей
// крутит усиление полосы. Замер — чистое время обработки блока.
#include "dsp/EQ8.h"
#include "dsp/LspDsp.h"

#include <lsp-plug.in/dsp/dsp.h>
#include <lsp-plug.in/dsp-units/dynamics/Compressor.h>
#include <lsp-plug.in/dsp-units/filters/DynamicFilters.h>
#include <lsp-plug.in/dsp-units/filters/common.h>
#include <lsp-plug.in/dsp-units/util/Sidechain.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace mixg;
using namespace mixg::dsp;

namespace {

constexpr int kSr     = 48000;
constexpr int kBlock  = 64;
constexpr int kBlocks = 20000;

double nowUs() {
    using clock = std::chrono::steady_clock;
    return std::chrono::duration<double, std::micro>(
               clock::now().time_since_epoch()).count();
}

float midiSin(int i) {
    return 0.4f * std::sin(2.0f * 3.14159265f * 1000.0f * i / kSr);
}

} // namespace

int main() {
    // ---------- Наш EQ8: динамическая полоса ----------
    std::vector<float> st(eq8Desc().state_bytes, 0.0f);
    eq8Desc().init(st.data(), kSr);
    {
        float v[eq8param::kNumParams];
        for (int i = 0; i < eq8param::kNumParams; ++i) v[i] = eq8Desc().params[i].def;
        // Динамическая полоса: bell 2 кГц, +6 дБ, агрессивный порог и ratio.
        v[eq8param::kDynBase + 0] = 2000.0f;   // freq
        v[eq8param::kDynBase + 1] = 6.0f;      // gain
        v[eq8param::kDynBase + 2] = 1.0f;      // q
        v[eq8param::kDynBase + 3] = 1.0f;      // enabled
        v[eq8param::kDynBase + 4] = -30.0f;    // threshold
        v[eq8param::kDynBase + 5] = 4.0f;      // ratio
        v[eq8param::kDynBase + 6] = 5.0f;      // attack
        v[eq8param::kDynBase + 7] = 80.0f;     // release
        v[eq8param::kDynBase + 8] = 18.0f;     // range
        v[eq8param::kDynBase + 9] = 0.0f;      // hold
        eq8Desc().set(st.data(), v, false);
    }

    std::vector<float> L(kBlock), R(kBlock);
    ScParams sc{};
    const double t0 = nowUs();
    for (int b = 0; b < kBlocks; ++b) {
        for (int i = 0; i < kBlock; ++i) { L[i] = midiSin(i); R[i] = L[i]; }
        eq8Desc().process(st.data(), L.data(), R.data(), kBlock, sc);
    }
    const double t1 = nowUs();
    std::printf("our EQ8 dyn band : %8.2f us/block\n", (t1 - t0) / kBlocks);

    // ---------- LSP ----------
    ::lsp::dsp::init();

    auto* scd = new ::lsp::dspu::Sidechain();
    scd->init(2, 0.5f);
    scd->set_sample_rate(kSr);
    scd->set_mode(::lsp::dspu::SCM_PEAK);
    scd->set_source(::lsp::dspu::SCS_AMAX);
    scd->set_stereo_mode(::lsp::dspu::SCSM_STEREO);
    scd->set_reactivity(0.01f);

    auto* cmp = new ::lsp::dspu::Compressor();
    cmp->set_sample_rate(kSr);
    cmp->set_mode(::lsp::dspu::CM_DOWNWARD);
    {
        const float thr = std::pow(10.0f, -30.0f / 20.0f);
        cmp->set_threshold(thr, 1.0f);
    }
    cmp->set_timings(5.0f, 80.0f);
    cmp->set_ratio(4.0f);
    cmp->set_knee(1.0f);   // knee — отношение 0..1, НЕ дБ; 0 → деление на ноль
    cmp->update_settings();

    auto* dyf = new ::lsp::dspu::DynamicFilters();
    dyf->init(1);
    dyf->set_sample_rate(kSr);
    {
        ::lsp::dspu::filter_params_t fp{};
        fp.nType    = ::lsp::dspu::FLT_BT_RLC_BELL;
        fp.nSlope   = 0;
        fp.fFreq    = 2000.0f;
        fp.fFreq2   = 0.0f;
        fp.fGain    = std::pow(10.0f, 6.0f / 20.0f);   // ЛИНЕЙНЫЙ
        fp.fQuality = 1.0f;
        dyf->set_params(0, &fp);
    }
    dyf->set_filter_active(0, true);

    std::vector<float> scBuf(kBlock), gain(kBlock), env(kBlock), outL(kBlock), outR(kBlock);
    float gMin = 1.0f, gMax = 0.0f;
    const double t2 = nowUs();
    for (int b = 0; b < kBlocks; ++b) {
        for (int i = 0; i < kBlock; ++i) { L[i] = midiSin(i); R[i] = L[i]; }
        const float* in[2] = { L.data(), R.data() };
        scd->process(scBuf.data(), in, kBlock);
        if (b == 0) std::printf("  after sc: sc[0]=%.6f sc[1]=%.6f\n", scBuf[0], scBuf[1]);
        cmp->process(gain.data(), env.data(), scBuf.data(), kBlock);
        if (b == 0) std::printf("  after cmp: gain[0]=%.6f gain[1]=%.6f env[0]=%.6f\n",
                                gain[0], gain[1], env[0]);
        dyf->process(0, outL.data(), L.data(), gain.data(), kBlock);
        if (b == 0) std::printf("  after dynf: out[0]=%.6f out[1]=%.6f\n", outL[0], outL[1]);
        for (int i = 0; i < kBlock; ++i) { if (gain[i] < gMin) gMin = gain[i]; if (gain[i] > gMax) gMax = gain[i]; }
    }
    const double t3 = nowUs();
    std::printf("LSP dyn band    : %8.2f us/block\n", (t3 - t2) / kBlocks);
    std::printf("gain range: %.4f .. %.4f  (VCA линейный; <1 = подавление)\n", gMin, gMax);

    delete dyf;
    delete cmp;
    delete scd;
    return 0;
}
