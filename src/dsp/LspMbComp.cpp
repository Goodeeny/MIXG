// MIX.G — native-ядро LSP Multiband Compressor (3 полосы) на lsp-dsp-units.
#include "dsp/LspMbComp.h"

#ifdef MIXG_HAVE_LSP_DSP

#include <lsp-plug.in/dsp/dsp.h>
#include <lsp-plug.in/dsp-units/util/Crossover.h>
#include <lsp-plug.in/dsp-units/dynamics/Compressor.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <new>

namespace mixg::dsp {
namespace {

using namespace lspmbparam;

inline float dbLin(float db) { return std::pow(10.f, db * 0.05f); }
inline float linDb(float x) { return x > 1e-12f ? 20.f * std::log10(x) : -240.f; }

struct Band {
    ::lsp::dspu::Compressor* comp = nullptr;
    float thrDb = -18, ratio = 4, atkMs = 20, relMs = 100, makeupDb = 0;
    float meterGr = 0;
};

// Один канал: СВОЙ Crossover (LR-фильтры хранят состояние!) + СВОИ
// компрессоры на полосы. Общий инстанс на L и R дал бы смешение каналов.
struct Channel {
    ::lsp::dspu::Crossover* xo = nullptr;
    Band band[kBands];
};

struct State {
    int sr = 48000;
    Channel ch[2];
    // Сайдчейн: отдельный Crossover для КЛЮЧА (моно) — только детекторы.
    ::lsp::dspu::Crossover* scXo = nullptr;
    float*  scKey[kBands] = { nullptr, nullptr, nullptr };  // полосы ключа (текущий блок)
    size_t  scKeyLen = 0;
    bool    useSc = false;

    float xoverLow = 300.f, xoverHigh = 3000.f;
    float inDb = 0, outDb = 0, dryDb = -80, wetDb = 0;

    float* gain = nullptr;
    float* env = nullptr;
    int cap = 0;
    float meters[3] = {0.f, 0.f, 0.f};
};

void pushBand(Band& b) {
    b.comp->set_attack_threshold(dbLin(b.thrDb));
    b.comp->set_release_threshold(dbLin(b.thrDb - 40.f));
    b.comp->set_timings(b.atkMs, b.relMs);
    b.comp->set_ratio(std::max(1.f, b.ratio));
    b.comp->set_knee(dbLin(-6.f));
    b.comp->set_mode(::lsp::dspu::CM_DOWNWARD);
    b.comp->update_settings();
}

// object = Channel*; subject = State* (scratch gain/env).
// Детектор берёт env из полосы ключа (если useSc) или из самой полосы.
void bandHandler(void* object, void* subject, size_t band, const float* data,
                 size_t first, size_t count) {
    auto* ch = static_cast<Channel*>(object);
    auto* s  = static_cast<State*>(subject);
    if (!ch || !s || band >= kBands || count == 0) return;
    Band& b = ch->band[band];
    if (!b.comp) return;
    const int n = static_cast<int>(count);
    if (n > s->cap) return;
    float* out = const_cast<float*>(data) + first;
    if (s->useSc && s->scKey[band] && s->scKeyLen >= static_cast<size_t>(n)) {
        for (int i = 0; i < n; ++i) s->env[i] = s->scKey[band][i];   // детектор по ключу
    } else {
        for (int i = 0; i < n; ++i) s->env[i] = out[i];              // детектор по сигналу
    }
    b.comp->process(s->gain, s->env, s->env, static_cast<size_t>(n));
    const float mk = dbLin(b.makeupDb);
    float minG = 1.f;
    for (int i = 0; i < n; ++i) {
        const float g = s->gain[i];
        if (g < minG) minG = g;
        out[i] *= g * mk;
    }
    b.meterGr = linDb(std::max(minG, 1e-6f));
}

// Ключевой Crossover: только копирует полосы в s->scKey (без компрессии).
void scHandler(void* object, void* subject, size_t band, const float* data,
               size_t first, size_t count) {
    auto* s = static_cast<State*>(subject);
    (void)object;
    if (!s || band >= kBands || count == 0) return;
    if (count > static_cast<size_t>(s->cap)) return;
    const float* src = data + first;
    for (size_t i = 0; i < count; ++i) s->scKey[band][i] = src[i];
    if (band == kBands - 1) s->scKeyLen = count;
}

bool initChannel(State& s, Channel& c) {
    c.xo = new (std::nothrow) ::lsp::dspu::Crossover();
    if (!c.xo) return false;
    c.xo->construct();
    if (!c.xo->init(kBands, static_cast<size_t>(s.cap))) return false;
    c.xo->set_sample_rate(static_cast<size_t>(s.sr));
    c.xo->set_slope(0, 2);
    c.xo->set_slope(1, 2);
    c.xo->set_frequency(0, s.xoverLow);
    c.xo->set_frequency(1, s.xoverHigh);
    for (int b = 0; b < kBands; ++b) c.xo->set_handler(static_cast<size_t>(b), &bandHandler, &c, &s);
    for (int b = 0; b < kBands; ++b) {
        c.band[b].comp = new (std::nothrow) ::lsp::dspu::Compressor();
        if (!c.band[b].comp) return false;
        c.band[b].comp->construct();
        c.band[b].comp->set_sample_rate(static_cast<size_t>(s.sr));
        pushBand(c.band[b]);
    }
    return true;
}

bool init(void* st, int sr) {
    auto& s = *static_cast<State*>(st);
    new (st) State();
    s.sr = sr > 0 ? sr : 48000;
    ::lsp::dsp::init();
    s.cap = 4096;
    s.gain = new (std::nothrow) float[s.cap];
    s.env  = new (std::nothrow) float[s.cap];
    if (!s.gain || !s.env) return false;
    std::memset(s.gain, 0, sizeof(float)*s.cap);
    std::memset(s.env, 0, sizeof(float)*s.cap);
    // Ключевой Crossover (моно) + буферы полос ключа.
    for (int b = 0; b < kBands; ++b) {
        s.scKey[b] = new (std::nothrow) float[s.cap];
        if (!s.scKey[b]) return false;
        std::memset(s.scKey[b], 0, sizeof(float)*s.cap);
    }
    s.scXo = new (std::nothrow) ::lsp::dspu::Crossover();
    if (!s.scXo) return false;
    s.scXo->construct();
    if (!s.scXo->init(kBands, static_cast<size_t>(s.cap))) return false;
    s.scXo->set_sample_rate(static_cast<size_t>(s.sr));
    s.scXo->set_slope(0, 2);
    s.scXo->set_slope(1, 2);
    s.scXo->set_frequency(0, s.xoverLow);
    s.scXo->set_frequency(1, s.xoverHigh);
    for (int b = 0; b < kBands; ++b) s.scXo->set_handler(static_cast<size_t>(b), &scHandler, nullptr, &s);
    return initChannel(s, s.ch[0]) && initChannel(s, s.ch[1]);
}

void set(void* st, const float* v, bool) {
    auto& s = *static_cast<State*>(st);
    for (int b = 0; b < kBands; ++b) {
        const float thr = std::clamp(v[band(b, BF_THR)], -72.f, 0.f);
        const float rat = std::clamp(v[band(b, BF_RATIO)], 1.f, 100.f);
        const float atk = std::clamp(v[band(b, BF_ATK)], 0.f, 500.f);
        const float rel = std::clamp(v[band(b, BF_REL)], 0.f, 5000.f);
        const float mk  = std::clamp(v[band(b, BF_MAKEUP)], -60.f, 60.f);
        for (int c = 0; c < 2; ++c) {
            Band& bb = s.ch[c].band[b];
            bb.thrDb = thr; bb.ratio = rat; bb.atkMs = atk; bb.relMs = rel; bb.makeupDb = mk;
        }
    }
    s.xoverLow  = std::clamp(v[kXoverLow], 50.f, 2000.f);
    s.xoverHigh = std::clamp(v[kXoverHigh], 500.f, 16000.f);
    if (s.xoverHigh <= s.xoverLow) s.xoverHigh = s.xoverLow * 2.f;
    s.inDb  = std::clamp(v[kInputGain], -80.f, 60.f);
    s.outDb = std::clamp(v[kOutputGain], -80.f, 60.f);
    s.dryDb = std::clamp(v[kDry], -80.f, 20.f);
    s.wetDb = std::clamp(v[kWet], -80.f, 20.f);
    s.useSc = (v[kSidechain] > 0.5f);

    if (s.ch[0].xo) {
        for (int c = 0; c < 2; ++c) {
            s.ch[c].xo->set_frequency(0, s.xoverLow);
            s.ch[c].xo->set_frequency(1, s.xoverHigh);
            for (int b = 0; b < kBands; ++b) if (s.ch[c].band[b].comp) pushBand(s.ch[c].band[b]);
        }
        if (s.scXo) {
            s.scXo->set_frequency(0, s.xoverLow);
            s.scXo->set_frequency(1, s.xoverHigh);
        }
    }
}

void destroy(void* st) {
    auto& s = *static_cast<State*>(st);
    delete[] s.gain; s.gain = nullptr;
    delete[] s.env; s.env = nullptr;
    for (int b = 0; b < kBands; ++b) { delete[] s.scKey[b]; s.scKey[b] = nullptr; }
    if (s.scXo) { s.scXo->destroy(); delete s.scXo; s.scXo = nullptr; }
    for (int c = 0; c < 2; ++c) {
        if (s.ch[c].xo) { s.ch[c].xo->destroy(); delete s.ch[c].xo; s.ch[c].xo = nullptr; }
        for (int b = 0; b < kBands; ++b)
            if (s.ch[c].band[b].comp) { s.ch[c].band[b].comp->destroy(); delete s.ch[c].band[b].comp; s.ch[c].band[b].comp = nullptr; }
    }
}

void reset(void* st) {
    auto& s = *static_cast<State*>(st);
    for (int c = 0; c < 2; ++c)
        for (int b = 0; b < kBands; ++b) if (s.ch[c].band[b].comp) {
            s.ch[c].band[b].comp->destroy(); s.ch[c].band[b].comp->construct();
            s.ch[c].band[b].comp->set_sample_rate(static_cast<size_t>(s.sr));
            pushBand(s.ch[c].band[b]);
        }
}

void process(void* st, float* L, float* R, PFrames frames, const ScParams& sc) {
    auto& s = *static_cast<State*>(st);
    if (!s.ch[0].xo) return;
    const int n = static_cast<int>(frames);
    if (n > s.cap) return;
    const float inGain = dbLin(s.inDb);
    const float outGain= dbLin(s.outDb);
    const float dry    = dbLin(s.dryDb);
    const float wet    = dbLin(s.wetDb);
    const bool stereo  = (R != L);

    // Сайдчейн: разложить КЛЮЧ по тем же полосам (детекторы возьмут его).
    s.scKeyLen = 0;
    const bool scActive = s.useSc && sc.active && sc.buffer != nullptr;
    if (scActive && s.scXo) {
        thread_local float key[4096];
        for (int i = 0; i < n; ++i) key[i] = sc.buffer[i] * sc.keyGain;
        s.scXo->process(key, static_cast<size_t>(n));
    }

    // L → Crossover канала 0 (свой state на канал). temp хранит wet-результат.
    thread_local float tmp[4096];
    for (int i = 0; i < n; ++i) tmp[i] = L[i] * inGain;
    s.ch[0].xo->process(tmp, static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) L[i] = L[i] * inGain * dry + tmp[i] * outGain * wet;

    if (stereo) {
        for (int i = 0; i < n; ++i) tmp[i] = R[i] * inGain;
        s.ch[1].xo->process(tmp, static_cast<size_t>(n));
        for (int i = 0; i < n; ++i) R[i] = R[i] * inGain * dry + tmp[i] * outGain * wet;
    }

    for (int b = 0; b < kBands; ++b)
        s.meters[b] = std::max(s.ch[0].band[b].meterGr, stereo ? s.ch[1].band[b].meterGr : -240.f);
}

void processMono(void* st, float* buf, PFrames frames, const ScParams& sc) {
    process(st, buf, buf, frames, sc);
}

int latency(const void*) { return 0; }

float meter(const void* st, int idx) {
    const auto& s = *static_cast<const State*>(st);
    return (idx >= 0 && idx < kBands) ? s.meters[idx] : 0.f;
}

const ParamDesc* buildParams() {
    static ParamDesc arr[kNumParams];
    static char names[kBands * kBandFields][24];
    static bool built = false;
    if (built) return arr;
    static const char* fnm[kBandFields] = { "thr", "ratio", "attack", "release", "makeup" };
    static const char* descs[kBandFields] = {
        "Порог полосы", "Степень сжатия полосы", "Атака полосы", "Восстановление полосы", "Makeup полосы"
    };
    int i = 0;
    for (int b = 0; b < kBands; ++b) {
        for (int f = 0; f < kBandFields; ++f) {
            std::snprintf(names[b*kBandFields+f], sizeof(names[0]), "band%d_%s", b+1, fnm[f]);
            ParamDesc p; p.name = names[b*kBandFields+f];
            switch (f) {
                case BF_THR:   p.min=-72; p.max=0;   p.def=-18; p.log=0; p.kind=0; p.unit="dB"; break;
                case BF_RATIO: p.min=1;   p.max=100; p.def=4;   p.log=1; p.kind=0; p.unit=":1"; break;
                case BF_ATK:   p.min=0;   p.max=500; p.def=20;  p.log=0; p.kind=0; p.unit="ms"; break;
                case BF_REL:   p.min=0;   p.max=5000;p.def=100; p.log=0; p.kind=0; p.unit="ms"; break;
                default:       p.min=-60; p.max=60;  p.def=0;   p.log=0; p.kind=0; p.unit="dB"; break;
            }
            p.desc = descs[f];
            arr[i++] = p;
        }
    }
    ParamDesc g;
    g.name="xover_low"; g.min=50; g.max=2000; g.def=300; g.log=1; g.kind=0; g.unit="Hz"; g.desc="Низ/Середина раздел"; arr[i++]=g;
    g.name="xover_high"; g.min=500; g.max=16000; g.def=3000; g.log=1; g.kind=0; g.unit="Hz"; g.desc="Середина/Верх раздел"; arr[i++]=g;
    g.name="input_gain"; g.min=-80; g.max=60; g.def=0; g.log=0; g.kind=0; g.unit="dB"; g.desc="Входной гейн"; arr[i++]=g;
    g.name="output_gain"; g.min=-80; g.max=60; g.def=0; g.log=0; g.kind=0; g.unit="dB"; g.desc="Выходной гейн"; arr[i++]=g;
    g.name="dry"; g.min=-80; g.max=20; g.def=-80; g.log=0; g.kind=0; g.unit="dB"; g.desc="Сухой сигнал"; arr[i++]=g;
    g.name="wet"; g.min=-80; g.max=20; g.def=0; g.log=0; g.kind=0; g.unit="dB"; g.desc="Обработанный сигнал"; arr[i++]=g;
    g.name="sidechain"; g.min=0; g.max=1; g.def=0; g.log=0; g.kind=1; g.unit=""; g.desc="Детектор по внешнему ключу (сайдчейн)"; arr[i++]=g;
    built = true;
    return arr;
}

const MeterDesc kMeters[3] = { { "gr_low", "dB" }, { "gr_mid", "dB" }, { "gr_high", "dB" } };

const KernelDesc kDesc = [] {
    KernelDesc d{};
    d.type = "lspmbcomp";
    d.n_params = kNumParams;
    d.n_meters = 3;
    d.state_bytes = static_cast<uint32_t>(sizeof(State));
    d.params = buildParams();
    d.meters = kMeters;
    d.init = &init; d.reset = &reset; d.set = &set; d.process = &process;
    d.processMono = &processMono; d.latency = &latency; d.meter = &meter; d.destroy = &destroy;
    d.n_plots = 0; d.plots = nullptr; d.plot = nullptr; d.capture = nullptr;
    return d;
}();

} // namespace

const KernelDesc* lspMbCompDesc() { return &kDesc; }

} // namespace mixg::dsp

#else
namespace mixg::dsp { const KernelDesc* lspMbCompDesc() { return nullptr; } }
#endif
