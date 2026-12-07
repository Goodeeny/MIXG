// MIX.G — нативное ядро Calf Phaser на реальном DSP Calf (LGPL-2.1+).
//
// simple_phaser объявлен в extern/calf/src/calf/audio_fx.h, а его методы в
// upstream лежат в audio_fx.cpp (тянет GUI-заголовки). Здесь мы определяем те
// же методы локально (1:1 с audio_fx.cpp) — чтобы не тащить giface/gtk.
#include "dsp/CalfPhaser.h"

#ifdef MIXG_HAVE_CALF_DSP

#include <calf/audio_fx.h>
#include <calf/onepole.h>
#include <calf/primitives.h>
#include <calf/inertia.h>

#include <cmath>
#include <cassert>
#include <new>

// ---- Определения методов simple_phaser (1:1 с upstream audio_fx.cpp) ----
namespace dsp {

simple_phaser::simple_phaser(int _max_stages, float* x1vals, float* y1vals) {
    max_stages = _max_stages;
    x1 = x1vals;
    y1 = y1vals;
    set_base_frq(1000);
    set_mod_depth(1000);
    set_fb(0);
    state = 0;
    cnt = 0;
    stages = 0;
    set_stages(_max_stages);
}

void simple_phaser::set_stages(int _stages) {
    if (_stages > stages) {
        assert(_stages <= max_stages);
        if (_stages > max_stages) _stages = max_stages;
        for (int i = stages; i < _stages; i++) {
            x1[i] = x1[stages - 1];
            y1[i] = y1[stages - 1];
        }
    }
    stages = _stages;
}

void simple_phaser::reset() {
    cnt = 0;
    state = 0;
    phase.set(0);
    for (int i = 0; i < max_stages; i++) x1[i] = y1[i] = 0;
    control_step();
}

void simple_phaser::control_step() {
    cnt = 0;
    int v = phase.get() + 0x40000000;
    int sign = v >> 31;
    v ^= sign;
    double vf = (double)((v >> 16) * (1.0 / 16384.0) - 1);
    float freq = base_frq * pow(2.0, vf * mod_depth / 1200.0);
    freq = dsp::clip<float>(freq, 10.0, 0.49 * sample_rate);
    stage1.set_ap_w(freq * (M_PI / 2.0) * odsr);
    if (lfo_active) phase += dphase * 32;
    for (int i = 0; i < stages; i++) {
        dsp::sanitize(x1[i]);
        dsp::sanitize(y1[i]);
    }
    dsp::sanitize(state);
}

void simple_phaser::process(float* buf_out, float* buf_in, int nsamples, bool active, float level_in, float level_out) {
    for (int i = 0; i < nsamples; i++) {
        cnt++;
        if (cnt == 32) control_step();
        float in = *buf_in++ * level_in;
        float fd = in + state * fb;
        for (int j = 0; j < stages; j++) fd = stage1.process_ap(fd, x1[j], y1[j]);
        state = fd;
        float sdry = in * gs_dry.get();
        float swet = fd * gs_wet.get();
        *buf_out++ = (sdry + (active ? swet : 0)) * level_out;
    }
}

float simple_phaser::freq_gain(float freq, float sr) const {
    typedef std::complex<double> cfloat;
    freq *= 2.0 * M_PI / sr;
    cfloat z = 1.0 / exp(cfloat(0.0, freq)); // z^-1
    cfloat p = cfloat(1.0);
    cfloat stg = stage1.h_z(z);
    for (int i = 0; i < stages; i++) p = p * stg;
    p = p / (cfloat(1.0) - cfloat(fb) * p);
    return std::abs(cfloat(gs_dry.get_last()) + cfloat(gs_wet.get_last()) * p);
}

} // namespace dsp

namespace mixg::dsp {
namespace {

using ::dsp::simple_phaser;

using namespace calfphaser;

enum { kMaxStages = 12 };

struct State {
    int sr = 48000;
    float x1[2][kMaxStages]{};
    float y1[2][kMaxStages]{};
    // simple_phaser не имеет default-ctor и читает x1/y1 в конструкторе —
    // поэтому конструируем (placement-new) уже по нулевым массивам.
    alignas(simple_phaser) unsigned char leftMem[sizeof(simple_phaser)]{};
    alignas(simple_phaser) unsigned char rightMem[sizeof(simple_phaser)]{};
    float lastRPhase = 0;
    float vals[kNumParams];
    float outPeak[2] = { 0.f, 0.f };

    simple_phaser& left()  { return *reinterpret_cast<simple_phaser*>(leftMem); }
    simple_phaser& right() { return *reinterpret_cast<simple_phaser*>(rightMem); }
};

void defaults(State& s) {
    for (int i = 0; i < 2; ++i)
        for (int j = 0; j < kMaxStages; ++j) { s.x1[i][j] = 0; s.y1[i][j] = 0; }
    s.vals[kFreq]      = 1000.0f;
    s.vals[kDepth]     = 1000.0f;
    s.vals[kRate]      = 0.63f;
    s.vals[kFb]        = 0.0f;
    s.vals[kStages]    = 6.0f;
    s.vals[kStereo]    = 90.0f;
    s.vals[kReset]     = 0.0f;
    s.vals[kAmount]    = 0.5f;
    s.vals[kDryAmount] = 0.5f;
    s.vals[kOn]        = 1.0f;
    s.vals[kLevelIn]   = 1.0f;
    s.vals[kLevelOut]  = 1.0f;
}

// Зеркало Calf phaser_audio_module::params_changed().
void pushParams(State& s) {
    const float* v = s.vals;
    s.left().set_dry(v[kDryAmount]);  s.right().set_dry(v[kDryAmount]);
    s.left().set_wet(v[kAmount]);     s.right().set_wet(v[kAmount]);
    s.left().set_rate(v[kRate]);      s.right().set_rate(v[kRate]);
    s.left().set_base_frq(v[kFreq]);  s.right().set_base_frq(v[kFreq]);
    s.left().set_mod_depth(v[kDepth]); s.right().set_mod_depth(v[kDepth]);
    s.left().set_fb(v[kFb]);          s.right().set_fb(v[kFb]);
    int stages = static_cast<int>(v[kStages]);
    if (stages < 1) stages = 1;
    if (stages > kMaxStages) stages = kMaxStages;
    s.left().set_stages(stages);      s.right().set_stages(stages);
    int lfoActive = v[kOn] > 0.5f ? 1 : 0;
    s.left().set_lfo_active(lfoActive); s.right().set_lfo_active(lfoActive);

    const float rPhase = v[kStereo] * (1.f / 360.f);
    if (v[kReset] >= 0.5f) {
        s.left().reset_phase(0.f);
        s.right().reset_phase(rPhase);
        s.lastRPhase = rPhase;
    } else if (std::fabs(rPhase - s.lastRPhase) > 0.0001f) {
        s.right().phase = s.left().phase;
        s.right().inc_phase(rPhase);
        s.lastRPhase = rPhase;
    }
}

bool init(void* st, int sr) {
    auto& s = *static_cast<State*>(st);
    new (st) State();
    s.sr = sr > 0 ? sr : 48000;
    defaults(s);
    new (&s.left())  simple_phaser(kMaxStages, s.x1[0], s.y1[0]);
    new (&s.right()) simple_phaser(kMaxStages, s.x1[1], s.y1[1]);
    s.left().setup(s.sr);  s.right().setup(s.sr);
    s.lastRPhase = s.vals[kStereo] * (1.f / 360.f);
    s.left().reset_phase(0.f);
    s.right().reset_phase(s.lastRPhase);
    pushParams(s);
    return true;
}

void set(void* st, const float* v, bool) {
    auto& s = *static_cast<State*>(st);
    for (int i = 0; i < kNumParams; ++i) s.vals[i] = v[i];
    if (s.vals[kStages] < 1)   s.vals[kStages] = 1;
    if (s.vals[kStages] > 12)  s.vals[kStages] = 12;
    if (s.vals[kDepth] < 0)    s.vals[kDepth] = 0;
    if (s.vals[kRate] <= 0)    s.vals[kRate] = 0.01f;
    pushParams(s);
}

void reset(void* st) {
    auto& s = *static_cast<State*>(st);
    s.left().reset(); s.right().reset();
    pushParams(s);
}

void process(void* st, float* L, float* R, PFrames frames, const ScParams&) {
    auto& s = *static_cast<State*>(st);
    const int n = static_cast<int>(frames);
    if (n <= 0) return;
    const bool str = (R != L);
    const bool active = s.vals[kOn] > 0.5f;
    s.left().process(L, L, n, active, s.vals[kLevelIn], s.vals[kLevelOut]);
    if (str) s.right().process(R, R, n, active, s.vals[kLevelIn], s.vals[kLevelOut]);

    float pkL = 0.f, pkR = 0.f;
    for (int i = 0; i < n; ++i) { const float a = std::fabs(L[i]); if (a > pkL) pkL = a; }
    if (str) { for (int i = 0; i < n; ++i) { const float a = std::fabs(R[i]); if (a > pkR) pkR = a; } }
    else pkR = pkL;
    const float decay = std::exp(-20.f * 0.11512925f * static_cast<float>(n) / static_cast<float>(s.sr));
    s.outPeak[0] = std::max(pkL, s.outPeak[0] * decay);
    s.outPeak[1] = std::max(pkR, s.outPeak[1] * decay);
}

void processMono(void* st, float* buf, PFrames frames, const ScParams& sc) { process(st, buf, buf, frames, sc); }

int latency(const void*) { return 0; }

bool plot(const void* st, int idx, float* out, int count) {
    const auto& s = *static_cast<const State*>(st);
    if (idx != 0 || count <= 0) return false;
    const float f0 = 20.f, f1 = 20000.f;
    for (int i = 0; i < count; ++i) {
        const float t = (count > 1) ? static_cast<float>(i) / (count - 1) : 0.f;
        const float f = f0 * std::pow(f1 / f0, t);
        const float gL = s.left().freq_gain(f, static_cast<float>(s.sr));
        const float gR = s.right().freq_gain(f, static_cast<float>(s.sr));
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
    { "freq",      20.0f,  20000.0f, 1000.0f, 0,1,"Hz", "Базовая частота фазовращателя" },
    { "depth",     0.0f,   4800.0f,  1000.0f, 0,0,"ct", "Глубина модуляции (в центах)" },
    { "rate",      0.01f,  20.0f,    0.63f,   0,1,"Hz", "Скорость LFO" },
    { "fb",        0.0f,   0.99f,    0.0f,    0,0,"",   "Обратная связь" },
    { "stages",    1.0f,   12.0f,    6.0f,    1,0,"",   "Число каскадов" },
    { "stereo",    0.0f,   360.0f,   90.0f,   0,0,"°",  "Фазовый сдвиг LFO между L и R" },
    { "reset",     0.0f,   1.0f,     0.0f,    1,0,"",   "Сброс фазы LFO (>0.5 — сброс)" },
    { "amount",    0.0f,   1.0f,     0.5f,    0,0,"",   "Уровень wet" },
    { "dryamount", 0.0f,   1.0f,     0.5f,    0,0,"",   "Уровень dry" },
    { "on",        0.0f,   1.0f,     1.0f,    1,0,"",   "Активность обработки (0/1)" },
    { "level_in",  0.0f,   4.0f,     1.0f,    0,0,"x",  "Входной уровень" },
    { "level_out", 0.0f,   4.0f,     1.0f,    0,0,"x",  "Выходной уровень" },
};

void destroy(void* st) {
    auto& s = *static_cast<State*>(st);
    s.left().~simple_phaser();
    s.right().~simple_phaser();
}

const MeterDesc kMeters[2] = { { "out_L", "dB" }, { "out_R", "dB" } };
const PlotDesc kPlots[1] = { { "Response", 0, 20.f, 20000.f, 128 } };

const KernelDesc kDesc = [] {
    KernelDesc d{};
    d.type = "calfphaser";
    d.n_params = kNumParams; d.n_meters = 2;
    d.state_bytes = static_cast<uint32_t>(sizeof(State));
    d.params = kParams; d.meters = kMeters;
    d.init=&init; d.reset=&reset; d.set=&set; d.process=&process; d.processMono=&processMono;
    d.latency=&latency; d.meter=&meter; d.destroy=&destroy;
    d.n_plots=1; d.plots=kPlots; d.plot=&plot; d.capture=nullptr;
    return d;
}();

} // namespace
const KernelDesc* calfPhaserDesc() { return &kDesc; }
} // namespace mixg::dsp

#else
namespace mixg::dsp { const KernelDesc* calfPhaserDesc() { return nullptr; } }
#endif
