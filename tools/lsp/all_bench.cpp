// MIX.G — единый «забег» всех нативных ядер, LSP DSP-путей и Calf.
//
// Все варианты меряются ОДИНАКОВО:
//   * стерео-вставка (2 in, 2 out);
//   * блок 64 кадра (наш RT-период);
//   * 24 инстанса (типичная сцена 24 каналов);
//   * вход — синус, амплитуда 0.25 (выше порогов);
//   * минимум из N прогонов (меньше шум планировщика ОС).
//
// Печатает us/блок на 24 инстанса, % бюджета и ns/сэмпл/канал.
// Сборка: tools/lsp/build_race.sh
#include <lsp-plug.in/dsp/dsp.h>
#include <lsp-plug.in/dsp-units/units.h>
#include <lsp-plug.in/dsp-units/dynamics/Compressor.h>
#include <lsp-plug.in/dsp-units/dynamics/Gate.h>
#include <lsp-plug.in/dsp-units/filters/Equalizer.h>
#include <lsp-plug.in/dsp-units/filters/Filter.h>

#include "dsp/Compressor.h"
#include "dsp/EQ8.h"
#include "dsp/Gate.h"
#include "dsp/Delay.h"

#define BENCHMARK_PLUGINS
#include <calf/giface.h>
#include <calf/modules_comp.h>
#include <calf/modules_filter.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace {

constexpr int    kInst   = 24;
constexpr int    kFrames = 64;
constexpr double kBudget = 1.0e6 * kFrames / 48000.0;

using clk = std::chrono::steady_clock;

struct Result { std::string name; double us = 0.0; };

double benchSec(int reps, const std::function<void()>& fn) {
    for (int i = 0; i < 300; ++i) fn();
    double best = 1e30;
    for (int r = 0; r < reps; ++r) {
        const auto t0 = clk::now();
        fn();
        const auto t1 = clk::now();
        const double us = std::chrono::duration<double, std::micro>(t1 - t0).count();
        if (us < best) best = us;
    }
    return best;
}

void fillSignal(float* L, float* R, int seed) {
    for (int f = 0; f < kFrames; ++f) {
        const float x = 0.25f * std::sin(0.13f * float(f + seed * 7));
        if (L) L[f] = x;
        if (R) R[f] = x;
    }
}

// ---------------- наши ядра ----------------
Result raceNative(const char* name, const mixg::KernelDesc& d,
                  const float* params, int nParams) {
    std::vector<std::vector<float>> st(kInst),
                                    L(kInst, std::vector<float>(kFrames)),
                                    R(kInst, std::vector<float>(kFrames));
    for (int i = 0; i < kInst; ++i) {
        st[i].assign((d.state_bytes + sizeof(float) - 1) / sizeof(float), 0.f);
        d.init(st[i].data(), 48000);
        std::vector<float> v(d.n_params);
        for (int p = 0; p < d.n_params; ++p) v[p] = d.params[p].def;
        for (int p = 0; p < nParams && p < d.n_params; ++p) v[p] = params[p];
        d.set(st[i].data(), v.data(), false);
        fillSignal(L[i].data(), R[i].data(), i);
    }
    mixg::ScParams sc{};
    const double us = benchSec(3000, [&] {
        for (int i = 0; i < kInst; ++i)
            d.process(st[i].data(), L[i].data(), R[i].data(), kFrames, sc);
    });
    for (int i = 0; i < kInst; ++i) if (d.destroy) d.destroy(st[i].data());
    return {name, us};
}

// ---------------- LSP ----------------
Result raceLspCompressor() {
    using namespace lsp::dspu;
    std::vector<std::unique_ptr<Compressor>> k(kInst);
    std::vector<std::vector<float>> R(kInst, std::vector<float>(kFrames)),
                                    E(kInst, std::vector<float>(kFrames));
    for (int i = 0; i < kInst; ++i) {
        k[i] = std::make_unique<Compressor>();
        k[i]->construct();
        k[i]->set_sample_rate(48000);
        k[i]->set_threshold(-18.f, -18.f);
        k[i]->set_ratio(4.f);
        k[i]->set_attack(5.f);
        k[i]->set_release(80.f);
        k[i]->set_knee(6.f);
        k[i]->update_settings();
        fillSignal(R[i].data(), nullptr, i);
    }
    const double us = benchSec(3000, [&] {
        for (int i = 0; i < kInst; ++i)
            k[i]->process(R[i].data(), E[i].data(), R[i].data(), kFrames);
    });
    return {"LSP Compressor", us};
}

Result raceLspGate() {
    using namespace lsp::dspu;
    std::vector<std::unique_ptr<Gate>> k(kInst);
    std::vector<std::vector<float>> B(kInst, std::vector<float>(kFrames)),
                                    E(kInst, std::vector<float>(kFrames));
    for (int i = 0; i < kInst; ++i) {
        k[i] = std::make_unique<Gate>();
        k[i]->construct();
        k[i]->set_sample_rate(48000);
        // reduction — ЛИНЕЙНЫЙ коэффициент подавления в закрытом состоянии
        // (0 по умолчанию = полностью закрыт). 0.01 = −40 дБ.
        k[i]->set_reduction(0.01f);
        k[i]->set_threshold(-40.f, -40.f);
        k[i]->update_settings();
        fillSignal(B[i].data(), nullptr, i);
    }
    const double us = benchSec(3000, [&] {
        for (int i = 0; i < kInst; ++i)
            k[i]->process(B[i].data(), E[i].data(), B[i].data(), kFrames);
    });
    return {"LSP Gate", us};
}

Result raceLspEqualizer() {
    using namespace lsp::dspu;
    std::vector<std::unique_ptr<Equalizer>> eq(kInst);
    std::vector<std::vector<float>> In(kInst, std::vector<float>(kFrames)),
                                    Out(kInst, std::vector<float>(kFrames));
    lsp::dspu::filter_params_t fp{};
    fp.nType = lsp::dspu::FLT_BT_RLC_BELL; fp.nSlope = 0; fp.fFreq = 1000.f; fp.fFreq2 = 0.f;
    fp.fGain = 6.f; fp.fQuality = 1.f;
    for (int i = 0; i < kInst; ++i) {
        eq[i] = std::make_unique<Equalizer>();
        eq[i]->init(8, 12, nullptr);
        eq[i]->set_mode(EQM_IIR);
        eq[i]->set_sample_rate(48000);
        for (int b = 0; b < 8; ++b) {
            fp.fFreq = 100.f * float(b + 1);
            eq[i]->set_params(size_t(b), &fp);
        }
        fillSignal(In[i].data(), nullptr, i);
    }
    const double us = benchSec(3000, [&] {
        for (int i = 0; i < kInst; ++i) eq[i]->process(Out[i].data(), In[i].data(), kFrames);
    });
    return {"LSP Peq8 (IIR)", us};
}

Result raceLspFilter() {
    using namespace lsp::dspu;
    std::vector<std::unique_ptr<Filter>> f(kInst);
    std::vector<std::vector<float>> A(kInst, std::vector<float>(kFrames)),
                                    B(kInst, std::vector<float>(kFrames));
    lsp::dspu::filter_params_t fp{};
    fp.nType = lsp::dspu::FLT_BT_RLC_BELL; fp.nSlope = 0; fp.fFreq = 1000.f; fp.fFreq2 = 0.f;
    fp.fGain = 6.f; fp.fQuality = 1.f;
    for (int i = 0; i < kInst; ++i) {
        f[i] = std::make_unique<Filter>();
        if (!f[i]->init(nullptr)) continue;   // своя FilterBank внутри
        f[i]->set_sample_rate(48000);
        f[i]->update(48000, &fp);
        fillSignal(A[i].data(), nullptr, i);
    }
    const double us = benchSec(3000, [&] {
        for (int i = 0; i < kInst; ++i) f[i]->process(B[i].data(), A[i].data(), kFrames);
    });
    return {"LSP Filter (1 band)", us};
}

// ---------------- Calf (как в их benchmark.cpp) ----------------
template <class Fx>
Result raceCalf(const char* name, const float* params, int nParams) {
    struct Inst {
        Fx fx;
        float in[2][kFrames]{};
        float out[2][kFrames]{};
        float p[Fx::param_count]{};
    };
    std::vector<std::unique_ptr<Inst>> v(kInst);
    for (int i = 0; i < kInst; ++i) {
        v[i] = std::make_unique<Inst>();
        auto& it = *v[i];
        for (int c = 0; c < Fx::out_count; ++c) { it.fx.outs[c] = it.out[c]; std::memset(it.out[c], 0, sizeof(it.out[c])); }
        for (int c = 0; c < Fx::in_count; ++c)  { it.fx.ins[c]  = it.in[c];  fillSignal(it.in[c], nullptr, i); }
        for (int p = 0; p < Fx::param_count; ++p) it.p[p] = 0.f;
        for (int p = 0; p < nParams && p < Fx::param_count; ++p) it.p[p] = params[p];
        for (int p = 0; p < Fx::param_count; ++p) it.fx.params[p] = &it.p[p];
        it.fx.set_sample_rate(48000);
        // ВАЖНО: params_changed() до activate() — activate() сам вызывает
        // process() c нулевым входом для сброса, и без параметров attack=-1
        // даёт NaN в огибающей (залипает навсегда).
        it.fx.params_changed();
        it.fx.activate();
    }
    const uint32_t mask = (1u << Fx::in_count) - 1u;
    const double us = benchSec(3000, [&] {
        for (int i = 0; i < kInst; ++i)
            v[i]->fx.process(0, kFrames, mask, mask);
    });
    return {name, us};
}


// Быстрая проверка «модуль не в bypass»: отношение выход/вход.
static double calfSanityRatio() {
    calf_plugins::compressor_audio_module fx;
    float in[2][256]{}, out[2][256]{};
    float p[calf_plugins::compressor_audio_module::param_count]{};
    p[calf_plugins::compressor_audio_module::param_level_in] = 1.f;
    p[calf_plugins::compressor_audio_module::param_mix] = 1.f;
    p[calf_plugins::compressor_audio_module::param_compression] = 1.f;
    p[calf_plugins::compressor_audio_module::param_threshold] = 0.12f;
    p[calf_plugins::compressor_audio_module::param_knee] = 40000.f;
    p[calf_plugins::compressor_audio_module::param_makeup] = 1.f;
    p[calf_plugins::compressor_audio_module::param_ratio]     = 2.f;
    p[calf_plugins::compressor_audio_module::param_attack]    = 0.1f;
    p[calf_plugins::compressor_audio_module::param_release]   = 100.f;
    for (int i = 0; i < calf_plugins::compressor_audio_module::param_count; ++i) fx.params[i] = &p[i];
    fx.ins[0] = in[0]; fx.ins[1] = in[1]; fx.outs[0] = out[0]; fx.outs[1] = out[1];
    fx.set_sample_rate(48000);
    fx.params_changed();
    fx.activate();
    for (int i = 0; i < 256; ++i) in[0][i] = in[1][i] = 0.8f;
    for (int b = 0; b < 20; ++b) { fx.params_changed(); fx.process(0, 256, 3, 3); }
    double si = 0, so = 0;
    for (int i = 0; i < 256; ++i) { si += std::fabs(in[0][i]); so += std::fabs(out[0][i]); }
    return si > 0 ? so / si : -1.0;
}

// ВНИМАНИЕ: dspu::Gate::process(out, env, in) пишет в out уже УМНОЖЕННЫЙ
// на gain сигнал (см. gate_x1_gain над тем же буфером). Сравниваем с входом.
static double lspGateSanityRatio() {
    lsp::dspu::Gate g;
    g.construct();
    g.set_sample_rate(48000);
    g.set_reduction(0.01f);
    g.set_threshold(-40.f, -40.f);
    g.update_settings();
    const int N = 64;
    float in[N], out[N], env[N];
    for (int i = 0; i < N; ++i) in[i] = 0.8f;
    for (int b = 0; b < 20; ++b) g.process(out, env, in, N);
    double si = 0, so = 0;
    for (int i = 0; i < N; ++i) { si += std::fabs(in[i]); so += std::fabs(out[i]); }
    return si > 0 ? so / si : -1.0;
}

} // namespace

int main() {
    lsp::dsp::init();
    lsp::dsp::context_t ctx;
    lsp::dsp::start(&ctx);

    std::vector<Result> r;

    // --- наши ---
    {
        float eqp[59] = {0};
        for (int b = 0; b < 8; ++b) {
            eqp[b*6+0] = 100.f * (b + 1);
            eqp[b*6+1] = 6.f;
            eqp[b*6+2] = 1.f;
            eqp[b*6+3] = 0.f;
            eqp[b*6+4] = 1.f;
            eqp[b*6+5] = 0.f;
        }
        r.push_back(raceNative("MIX.G EQ8",   mixg::dsp::eq8Desc(),   eqp, 48));

        float g[16] = {0}; g[0] = -40.f;
        r.push_back(raceNative("MIX.G Gate",  mixg::dsp::gateDesc(),  g, 16));

        float cmp[8] = { -18.f, 4.f, 5.f, 80.f, 0.f, 6.f, 0.f, 0.f };
        r.push_back(raceNative("MIX.G Comp",  mixg::dsp::compDesc(),  cmp, 8));

        float dl[8] = { 250.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f };
        r.push_back(raceNative("MIX.G Delay", mixg::dsp::delayDesc(), dl, 8));
    }

    // --- LSP ---
    r.push_back(raceLspCompressor());
    r.push_back(raceLspGate());
    r.push_back(raceLspEqualizer());
    r.push_back(raceLspFilter());

    // --- Calf ---
    {
        // Порядок параметров — из calf/modules_comp.h (param_threshold, ratio, attack, release,
        // makeup, stereo_link, detection, knee, bypass).
        float cparams[calf_plugins::compressor_audio_module::param_count] = {0};
        cparams[calf_plugins::compressor_audio_module::param_level_in]  = 1.f;
        cparams[calf_plugins::compressor_audio_module::param_mix]       = 1.f;   // 0 = bypass
        // НЕ 10 (это линейный порог = +20 дБ); берём 0.12 (−18 дБ) как у нас.
        cparams[calf_plugins::compressor_audio_module::param_threshold] = 0.12f;
        cparams[calf_plugins::compressor_audio_module::param_ratio]     = 2.f;
        cparams[calf_plugins::compressor_audio_module::param_attack]    = 0.1f;
        cparams[calf_plugins::compressor_audio_module::param_release]   = 100.f;
        // makeup — ЛИНЕЙНЫЙ множитель (1.0 = 0 дБ); 0 = полная тишина.
        cparams[calf_plugins::compressor_audio_module::param_makeup]    = 1.f;
        // knee: обязателен > 1 (внутри sqrt(knee)); 40000 — дефолт их benchmark.cpp.
        cparams[calf_plugins::compressor_audio_module::param_knee]      = 40000.f;
        cparams[calf_plugins::compressor_audio_module::param_compression] = 1.f;
        r.push_back(raceCalf<calf_plugins::compressor_audio_module>("Calf Comp", cparams,
                      calf_plugins::compressor_audio_module::param_count));

        float fparams[calf_plugins::filter_audio_module::param_count] = {0};
        fparams[calf_plugins::filter_audio_module::param_level_in]  = 1.f;
        fparams[calf_plugins::filter_audio_module::param_level_out] = 1.f;
        fparams[calf_plugins::filter_audio_module::par_cutoff]    = 500.f;
        fparams[calf_plugins::filter_audio_module::par_resonance] = 3.f;
        fparams[calf_plugins::filter_audio_module::par_mode]      = 2.f;
        r.push_back(raceCalf<calf_plugins::filter_audio_module>("Calf Filter", fparams,
                      calf_plugins::filter_audio_module::param_count));
    }

    std::printf("sanity (out/in, !=1 значит обрабатывает): CalfComp %.3f  LSPGate %.3f\n",
                calfSanityRatio(), lspGateSanityRatio());

    std::sort(r.begin(), r.end(), [](const Result& a, const Result& b) { return a.us < b.us; });

    std::printf("\n=== %d инстансов × %d кадров, стерео (бюджет %.1f us) ===\n", kInst, kFrames, kBudget);
    std::printf("%-24s %10s %9s %12s\n", "провайдер / ядро", "us/блок", "% бюджета", "ns/сэмп/кан");
    for (const auto& x : r) {
        if (x.us <= 0) continue;
        std::printf("%-24s %10.2f %8.2f%% %12.1f\n", x.name.c_str(), x.us,
                    100.0 * x.us / kBudget, x.us * 1000.0 / (kFrames * kInst));
    }
    lsp::dsp::finish(&ctx);
    return 0;
}
