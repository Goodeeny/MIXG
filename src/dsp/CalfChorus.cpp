// MIX.G — нативное ядро Calf Multi Chorus на реальном DSP Calf (LGPL-2.1+).
//
// Источник: extern/calf/src/calf/{multichorus,audio_fx,delay,biquad,primitives,...}.h
// Класс dsp::multichorus<> + sine_multi_lfo<> + filter_sum<biquad_d2,biquad_d2>
// берём как есть (header-only). Параметры повторяют плагин Calf «Multi Chorus»
// (metadata.multichorus): delay, depth, rate, stereo, voices, vphase, amount,
// dryamount, freq, freq2, q, overlap, on, level_in, level_out.
#include "dsp/CalfChorus.h"

#ifdef MIXG_HAVE_CALF_DSP

#include <calf/multichorus.h>
#include <calf/audio_fx.h>
#include <calf/biquad.h>
#include <calf/primitives.h>
#include <calf/fixed_point.h>
#include <calf/inertia.h>
#include <calf/onepole.h>
#include <calf/delay.h>
#include <calf/buffer.h>

#include <cmath>
#include <new>

namespace mixg::dsp {
namespace {

using ::dsp::multichorus;
using ::dsp::sine_multi_lfo;
using ::dsp::filter_sum;
using ::dsp::biquad_d2;
using ::dsp::chorus_phase;

typedef multichorus<float, sine_multi_lfo<float, 8>, filter_sum<biquad_d2, biquad_d2>, 4096> Chorus;

using namespace calfchorus;

struct State {
    int sr = 48000;
    Chorus left, right;
    float lastRPhase = -1;
    float freqOld = -1, freq2Old = -1, qOld = -1;
    float vals[kNumParams];
    // Выходной пик-метр (L/R), со спадом ~20 dB/с.
    float outPeak[2] = { 0.f, 0.f };
};

void defaults(State& s) {
    s.vals[kDelay]     = 5.0f;
    s.vals[kDepth]     = 2.5f;
    s.vals[kRate]      = 0.63f;
    s.vals[kStereo]    = 90.0f;
    s.vals[kVoices]    = 8.0f;
    s.vals[kVphase]    = 90.0f;
    s.vals[kAmount]    = 0.5f;
    s.vals[kDryAmount] = 0.5f;
    s.vals[kFreq]      = 4000.0f;
    s.vals[kFreq2]     = 8000.0f;
    s.vals[kQ]         = 0.707f;
    s.vals[kOverlap]   = 0.35f;
    s.vals[kOn]        = 1.0f;
    s.vals[kLevelIn]   = 1.0f;
    s.vals[kLevelOut]  = 1.0f;
}

// Зеркало Calf multichorus_audio_module::params_changed().
void pushParams(State& s) {
    const float* v = s.vals;
    const float dry = v[kDryAmount];
    const float wet = v[kAmount];
    const float rate = v[kRate];
    const float minDelay = v[kDelay] / 1000.0f;
    const float modDepth = v[kDepth] / 1000.0f;
    const float overlap = v[kOverlap];
    const int lfoActive = v[kOn] > 0.5f ? 1 : 0;

    s.left.set_dry(dry);   s.right.set_dry(dry);
    s.left.set_wet(wet);   s.right.set_wet(wet);
    s.left.set_rate(rate); s.right.set_rate(rate);
    s.left.set_min_delay(minDelay); s.right.set_min_delay(minDelay);
    s.left.set_mod_depth(modDepth); s.right.set_mod_depth(modDepth);
    s.left.set_lfo_active(lfoActive); s.right.set_lfo_active(lfoActive);

    int voices = static_cast<int>(v[kVoices]);
    if (voices < 1) voices = 1;
    if (voices > 8) voices = 8;
    s.left.lfo.set_voices(voices); s.right.lfo.set_voices(voices);
    s.left.lfo.set_overlap(overlap); s.right.lfo.set_overlap(overlap);

    const float vphase = v[kVphase] * (1.f / 360.f);
    s.left.lfo.vphase = s.right.lfo.vphase = vphase * (4096.f / std::max(voices - 1, 1));

    const float rPhase = v[kStereo] * (1.f / 360.f);
    if (std::fabs(rPhase - s.lastRPhase) > 0.0001f) {
        s.right.lfo.phase = s.left.lfo.phase;
        s.right.lfo.phase += chorus_phase(rPhase * 4096.f);
        s.lastRPhase = rPhase;
    }

    if (v[kFreq] != s.freqOld || v[kFreq2] != s.freq2Old || v[kQ] != s.qOld) {
        s.left.post.f1.set_bp_rbj(v[kFreq], v[kQ], s.sr);
        s.left.post.f2.set_bp_rbj(v[kFreq2], v[kQ], s.sr);
        s.right.post.f1.copy_coeffs(s.left.post.f1);
        s.right.post.f2.copy_coeffs(s.left.post.f2);
        s.freqOld = v[kFreq]; s.freq2Old = v[kFreq2]; s.qOld = v[kQ];
    }
}

bool init(void* st, int sr) {
    auto& s = *static_cast<State*>(st);
    new (st) State();
    s.sr = sr > 0 ? sr : 48000;
    defaults(s);
    s.left.setup(s.sr);
    s.right.setup(s.sr);
    pushParams(s);
    return true;
}

void set(void* st, const float* v, bool) {
    auto& s = *static_cast<State*>(st);
    for (int i = 0; i < kNumParams; ++i) s.vals[i] = v[i];
    if (s.vals[kVoices] < 1) s.vals[kVoices] = 1;
    if (s.vals[kVoices] > 8) s.vals[kVoices] = 8;
    if (s.vals[kQ] < 0.01f) s.vals[kQ] = 0.01f;
    pushParams(s);
}

void reset(void* st) {
    auto& s = *static_cast<State*>(st);
    s.left.reset(); s.right.reset();
    s.lastRPhase = -1;
    pushParams(s);
}

void process(void* st, float* L, float* R, PFrames frames, const ScParams&) {
    auto& s = *static_cast<State*>(st);
    const int n = static_cast<int>(frames);
    if (n <= 0) return;
    const bool str = (R != L);
    s.left.process(L, L, n, s.vals[kOn] > 0.5f, s.vals[kLevelIn], s.vals[kLevelOut]);
    if (str) s.right.process(R, R, n, s.vals[kOn] > 0.5f, s.vals[kLevelIn], s.vals[kLevelOut]);

    // Пик выхода L/R + спад ~20 дБ/с (аналогично PPM).
    float pkL = 0.f, pkR = 0.f;
    for (int i = 0; i < n; ++i) { const float a = std::fabs(L[i]); if (a > pkL) pkL = a; }
    if (str) { for (int i = 0; i < n; ++i) { const float a = std::fabs(R[i]); if (a > pkR) pkR = a; } }
    else pkR = pkL;
    const float decay = std::exp(-20.f * 0.11512925f * static_cast<float>(n) / static_cast<float>(s.sr)); // 20 дБ/с в лин.
    s.outPeak[0] = std::max(pkL, s.outPeak[0] * decay);
    s.outPeak[1] = std::max(pkR, s.outPeak[1] * decay);
}

void processMono(void* st, float* buf, PFrames frames, const ScParams& sc) { process(st, buf, buf, frames, sc); }

int latency(const void*) { return 0; }

// АЧХ (kind 0): усреднённая по L/R магнитуда |H(f)| chorus-структуры
// на лог-сетке 20..20000 Гц (как в UI EQ).
bool plot(const void* st, int idx, float* out, int count) {
    const auto& s = *static_cast<const State*>(st);
    if (idx != 0 || count <= 0) return false;
    const float f0 = 20.f, f1 = 20000.f;
    for (int i = 0; i < count; ++i) {
        const float t = (count > 1) ? static_cast<float>(i) / (count - 1) : 0.f;
        const float f = f0 * std::pow(f1 / f0, t);
        const float gL = s.left.freq_gain(f, static_cast<float>(s.sr));
        const float gR = s.right.freq_gain(f, static_cast<float>(s.sr));
        const float g = 0.5f * (gL + gR);
        out[i] = 20.f * std::log10(std::max(g, 1e-4f));
    }
    return true;
}

float meter(const void* st, int idx) {
    const auto& s = *static_cast<const State*>(st);
    const float p = (idx == 0) ? s.outPeak[0] : (idx == 1 ? s.outPeak[1] : 0.f);
    return p > 1e-6f ? 20.f * std::log10(p) : -120.f;
}

const ParamDesc kParams[kNumParams] = {
    { "delay",     0.5f,  20.0f, 5.0f,   0,1,"ms", "Минимальная задержка (базовая)" },
    { "depth",     0.0f,  20.0f, 2.5f,   0,0,"ms", "Глубина модуляции задержки" },
    { "rate",      0.05f, 20.0f, 0.63f,  0,1,"Hz", "Скорость LFO" },
    { "stereo",    0.0f,  360.0f, 90.0f, 0,0,"°",  "Фазовый сдвиг LFO между L и R" },
    { "voices",    1.0f,  8.0f,  8.0f,   1,0,"",   "Число голосов (тапов)" },
    { "vphase",    0.0f,  360.0f, 90.0f, 0,0,"°",  "Фазовый сдвиг между голосами" },
    { "amount",    0.0f,  1.0f,  0.5f,   0,0,"",   "Уровень wet" },
    { "dryamount", 0.0f,  1.0f,  0.5f,   0,0,"",   "Уровень dry" },
    { "freq",      20.0f, 20000.0f, 4000.0f, 0,1,"Hz", "Центр полосового фильтра 1 (post)" },
    { "freq2",     20.0f, 20000.0f, 8000.0f, 0,1,"Hz", "Центр полосового фильтра 2 (post)" },
    { "q",         0.1f,  20.0f, 0.707f, 0,1,"",   "Добротность полосовых" },
    { "overlap",   0.0f,  1.0f,  0.35f,  0,0,"",   "Перекрытие голосов" },
    { "on",        0.0f,  1.0f,  1.0f,   1,0,"",   "Активность обработки (0/1)" },
    { "level_in",  0.0f,  4.0f,  1.0f,   0,0,"x",  "Входной уровень" },
    { "level_out", 0.0f,  4.0f,  1.0f,   0,0,"x",  "Выходной уровень" },
};

void destroy(void* st) {
    auto& s = *static_cast<State*>(st);
    (void)s;
}

const MeterDesc kMeters[2] = { { "out_L", "dB" }, { "out_R", "dB" } };
const PlotDesc kPlots[1] = { { "Response", 0, 20.f, 20000.f, 128 } };

const KernelDesc kDesc = [] {
    KernelDesc d{};
    d.type = "calfchorus";
    d.n_params = kNumParams; d.n_meters = 2;
    d.state_bytes = static_cast<uint32_t>(sizeof(State));
    d.params = kParams; d.meters = kMeters;
    d.init=&init; d.reset=&reset; d.set=&set; d.process=&process; d.processMono=&processMono;
    d.latency=&latency; d.meter=&meter; d.destroy=&destroy;
    d.n_plots=1; d.plots=kPlots; d.plot=&plot; d.capture=nullptr;
    return d;
}();

} // namespace
const KernelDesc* calfChorusDesc() { return &kDesc; }
} // namespace mixg::dsp

#else
namespace mixg::dsp { const KernelDesc* calfChorusDesc() { return nullptr; } }
#endif
