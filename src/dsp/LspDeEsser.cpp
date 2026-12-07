// MIX.G — native-ядро LSP De-esser на lsp-dsp-units.
#include "dsp/LspDeEsser.h"

#ifdef MIXG_HAVE_LSP_DSP

#include <lsp-plug.in/dsp/dsp.h>
#include <lsp-plug.in/dsp-units/filters/ButterworthFilter.h>
#include <lsp-plug.in/dsp-units/dynamics/Compressor.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>

namespace mixg::dsp {
namespace {

using namespace lspdeess;

inline float dbLin(float db) { return std::pow(10.f, db * 0.05f); }

// Один канал: HPF (выделяет ВЧ) + компрессор на ВЧ.
struct Channel {
    ::lsp::dspu::ButterworthFilter* hpf = nullptr;
    ::lsp::dspu::Compressor* comp = nullptr;
};

struct State {
    int sr = 48000;
    Channel ch[2];
    float freq = 6000, thrDb = -18, ratio = 4, atkMs = 1, relMs = 50, rangeDb = -60;
    float inDb = 0, outDb = 0, mix = 1;
    float* high = nullptr;   // ВЧ-полоса
    float* src  = nullptr;   // вход HPF (нельзя in-place для Butterworth LSP)
    float* gain = nullptr;
    float* env = nullptr;
    int cap = 0;
    float meterGr = 0;
};

void pushComp(State& s, ::lsp::dspu::Compressor* c) {
    c->set_attack_threshold(dbLin(s.thrDb));
    c->set_release_threshold(dbLin(s.thrDb - 40.f));
    c->set_timings(s.atkMs, s.relMs);
    c->set_ratio(std::max(1.f, s.ratio));
    c->set_knee(dbLin(-6.f));
    c->set_mode(::lsp::dspu::CM_DOWNWARD);
    c->update_settings();
}

bool initChannel(State& s, Channel& c) {
    c.hpf = new (std::nothrow) ::lsp::dspu::ButterworthFilter();
    if (!c.hpf) return false;
    c.hpf->construct();
    c.hpf->init();
    c.hpf->set_order(4);
    c.hpf->set_filter_type(::lsp::dspu::BW_FLT_TYPE_HIGHPASS);
    c.hpf->set_sample_rate(static_cast<size_t>(s.sr));
    c.hpf->set_cutoff_frequency(s.freq);

    c.comp = new (std::nothrow) ::lsp::dspu::Compressor();
    if (!c.comp) return false;
    c.comp->construct();
    c.comp->set_sample_rate(static_cast<size_t>(s.sr));
    pushComp(s, c.comp);
    return true;
}

bool init(void* st, int sr) {
    auto& s = *static_cast<State*>(st);
    new (st) State();
    s.sr = sr > 0 ? sr : 48000;
    ::lsp::dsp::init();
    s.cap = 4096;
    s.high = new (std::nothrow) float[s.cap];
    s.src  = new (std::nothrow) float[s.cap];
    s.gain = new (std::nothrow) float[s.cap];
    s.env  = new (std::nothrow) float[s.cap];
    if (!s.high || !s.src || !s.gain || !s.env) return false;
    std::memset(s.high, 0, sizeof(float)*s.cap);
    std::memset(s.src, 0, sizeof(float)*s.cap);
    std::memset(s.gain, 0, sizeof(float)*s.cap);
    std::memset(s.env, 0, sizeof(float)*s.cap);
    return initChannel(s, s.ch[0]) && initChannel(s, s.ch[1]);
}

void set(void* st, const float* v, bool) {
    auto& s = *static_cast<State*>(st);
    const float newFreq = std::clamp(v[kFreq], 1000.f, 16000.f);
    s.thrDb   = std::clamp(v[kThreshold], -72.f, 0.f);
    s.ratio   = std::clamp(v[kRatio], 1.f, 100.f);
    s.atkMs   = std::clamp(v[kAttack], 0.f, 100.f);
    s.relMs   = std::clamp(v[kRelease], 1.f, 1000.f);
    s.rangeDb = std::clamp(v[kRange], -72.f, 0.f);
    s.inDb    = std::clamp(v[kInput], -80.f, 60.f);
    s.outDb   = std::clamp(v[kOutput], -80.f, 60.f);
    s.mix     = std::clamp(v[kMix], 0.f, 1.f);
    const bool freqChanged = (newFreq != s.freq);
    s.freq = newFreq;
    for (int c = 0; c < 2; ++c) {
        if (!s.ch[c].hpf) continue;
        if (freqChanged) s.ch[c].hpf->set_cutoff_frequency(s.freq);
        if (s.ch[c].comp) pushComp(s, s.ch[c].comp);
    }
}

void destroy(void* st) {
    auto& s = *static_cast<State*>(st);
    delete[] s.high; s.high = nullptr;
    delete[] s.src;  s.src = nullptr;
    delete[] s.gain; s.gain = nullptr;
    delete[] s.env;  s.env = nullptr;
    for (int c = 0; c < 2; ++c) {
        if (s.ch[c].hpf) { s.ch[c].hpf->destroy(); delete s.ch[c].hpf; s.ch[c].hpf = nullptr; }
        if (s.ch[c].comp) { s.ch[c].comp->destroy(); delete s.ch[c].comp; s.ch[c].comp = nullptr; }
    }
}

void reset(void* st) {
    auto& s = *static_cast<State*>(st);
    for (int c = 0; c < 2; ++c) {
        if (s.ch[c].hpf) { s.ch[c].hpf->destroy(); s.ch[c].hpf->construct(); s.ch[c].hpf->init();
            s.ch[c].hpf->set_order(4); s.ch[c].hpf->set_filter_type(::lsp::dspu::BW_FLT_TYPE_HIGHPASS);
            s.ch[c].hpf->set_sample_rate((size_t)s.sr); s.ch[c].hpf->set_cutoff_frequency(s.freq); }
        if (s.ch[c].comp) { s.ch[c].comp->destroy(); s.ch[c].comp->construct();
            s.ch[c].comp->set_sample_rate((size_t)s.sr); pushComp(s, s.ch[c].comp); }
    }
}

// Обработка канала: HPF изолирует ВЧ → детектор-компрессор даёт gain по ВЧ-огибающей
// → применяем этот gain к полному сигналу (без фазового вычитания high/low, которое
// из-за IIR-фазы давало артефакты/усиление). НЧ почти не трогаются (детектор по ВЧ).
void processCh(State& s, int c, float* x, int n, float inGain, float outGain) {
    Channel& ch = s.ch[c];
    for (int i = 0; i < n; ++i) s.src[i] = x[i] * inGain;
    ch.hpf->process_overwrite(s.high, s.src, static_cast<size_t>(n));   // ВЧ-полоса как КЛЮЧ
    for (int i = 0; i < n; ++i) s.env[i] = s.high[i];
    ch.comp->process(s.gain, s.env, s.env, static_cast<size_t>(n));
    float minG = 1.f;
    for (int i = 0; i < n; ++i) {
        const float g = s.gain[i];
        if (g < minG) minG = g;
        const float dryX = s.src[i];
        // gain применяем к полному сигналу (duck высоких при шипящих).
        const float wet = dryX * g;
        x[i] = (dryX * (1.f - s.mix) + wet * s.mix) * outGain;
    }
    s.meterGr = 20.f * std::log10(std::max(minG, 1e-6f));
}

void process(void* st, float* L, float* R, PFrames frames, const ScParams&) {
    auto& s = *static_cast<State*>(st);
    if (!s.ch[0].hpf) return;
    const int n = static_cast<int>(frames);
    if (n > s.cap) return;
    const float inGain = dbLin(s.inDb), outGain = dbLin(s.outDb);
    const bool stereo = (R != L);
    processCh(s, 0, L, n, inGain, outGain);
    if (stereo) processCh(s, 1, R, n, inGain, outGain);
}

void processMono(void* st, float* buf, PFrames frames, const ScParams& sc) { process(st, buf, buf, frames, sc); }
int latency(const void*) { return 0; }
float meter(const void* st, int idx) { return idx == 0 ? static_cast<const State*>(st)->meterGr : 0.f; }

const ParamDesc kParams[kNumParams] = {
    { "freq",      1000, 16000, 6000, 0,1,"Hz",  "Частота срабатывания (ВЧ-полоса)" },
    { "threshold", -72,   0,   -18,  0,0,"dB",  "Порог срабатывания" },
    { "ratio",      1,   100,   4,   0,1,":1",  "Степень подавления ВЧ" },
    { "attack",     0,   100,   1,   0,1,"ms",  "Время атаки" },
    { "release",    1,  1000,  50,   0,1,"ms",  "Время восстановления" },
    { "range",     -72,   0,   -60,  0,0,"dB",  "Максимальное подавление" },
    { "input_gain",-80,  60,    0,   0,0,"dB",  "Входной гейн" },
    { "output_gain",-80, 60,    0,   0,0,"dB",  "Выходной гейн" },
    { "mix",        0,    1,    1,   0,0,"",    "Баланс обработки (0 сухой, 1 wet)" },
};

const MeterDesc kMeters[1] = { { "gain_reduction", "dB" } };

const KernelDesc kDesc = [] {
    KernelDesc d{};
    d.type = "lspdeesser";
    d.n_params = kNumParams; d.n_meters = 1;
    d.state_bytes = static_cast<uint32_t>(sizeof(State));
    d.params = kParams; d.meters = kMeters;
    d.init=&init; d.reset=&reset; d.set=&set; d.process=&process; d.processMono=&processMono;
    d.latency=&latency; d.meter=&meter; d.destroy=&destroy;
    d.n_plots=0; d.plots=nullptr; d.plot=nullptr; d.capture=nullptr;
    return d;
}();

} // namespace
const KernelDesc* lspDeEsserDesc() { return &kDesc; }
} // namespace mixg::dsp

#else
namespace mixg::dsp { const KernelDesc* lspDeEsserDesc() { return nullptr; } }
#endif
