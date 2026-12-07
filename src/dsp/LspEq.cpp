// MIX.G — native-ядро LSP Parametric EQ x16 (реализация поверх lsp-dsp-units).
#include "dsp/LspEq.h"

#ifdef MIXG_HAVE_LSP_DSP

#include <lsp-plug.in/dsp/dsp.h>
#include <lsp-plug.in/dsp-units/filters/Equalizer.h>
#include <lsp-plug.in/dsp-units/filters/common.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <new>
#include <vector>

namespace mixg::dsp {
namespace {

using namespace lspeqparam;

inline float dbLin(float db) { return std::pow(10.f, db * 0.05f); }

// Компактный набор типов полос для живого микшера (UI-селектор 0..7).
// Индексы совпадают с filter_type_t из lsp-dsp-units (APO-биквады).
enum BandType : int {
    BT_OFF = 0,      // FLT_NONE
    BT_PEAK,         // FLT_DR_APO_PEAKING
    BT_LOSHELF,      // FLT_DR_APO_LOSHELF
    BT_HISHELF,      // FLT_DR_APO_HISHELF
    BT_HIPASS,       // FLT_DR_APO_HIPASS
    BT_LOPASS,       // FLT_DR_APO_LOPASS
    BT_NOTCH,        // FLT_DR_APO_NOTCH
    BT_BANDPASS,     // FLT_DR_APO_BANDPASS
    BT_COUNT
};

// Ring-band type → filter_type_t + применять ли gain/q.
int mapType(int t) {
    using namespace lsp::dspu;
    switch (t) {
        case BT_PEAK:     return FLT_DR_APO_PEAKING;
        case BT_LOSHELF:  return FLT_DR_APO_LOSHELF;
        case BT_HISHELF:  return FLT_DR_APO_HISHELF;
        case BT_HIPASS:   return FLT_DR_APO_HIPASS;
        case BT_LOPASS:   return FLT_DR_APO_LOPASS;
        case BT_NOTCH:    return FLT_DR_APO_NOTCH;
        case BT_BANDPASS: return FLT_DR_APO_BANDPASS;
        default:          return FLT_NONE;
    }
}

struct State {
    int sr = 48000;
    ::lsp::dspu::Equalizer* eq = nullptr;

    // Параметры полос (для повторного применения и freq_chart).
    int   bandType[kBands] = {0};
    float bandFreq[kBands] = {1000.f};
    float bandGain[kBands] = {0.f};
    float bandQ[kBands]    = {0.707f};

    float inDb = 0, outDb = 0, dryDb = -80, wetDb = 0;

    float* buf = nullptr;   // временный моно-буфер для процесса
    int    cap = 0;
    float meters[1] = {0.f};
};

// Параметры по умолчанию: 16 выключенных полос, логарифмически по частоте.
void defaultBands(State& s) {
    for (int b = 0; b < kBands; ++b) {
        s.bandType[b] = BT_OFF;
        // 30..18000 Гц логарифмически.
        const float t = static_cast<float>(b) / (kBands - 1);
        s.bandFreq[b] = 30.f * std::pow(600.f, t);
        s.bandGain[b] = 0.f;
        s.bandQ[b]    = 0.707f;
    }
}

void pushBand(State& s, int b) {
    ::lsp::dspu::filter_params_t fp;
    fp.nType   = static_cast<uint32_t>(mapType(s.bandType[b]));
    fp.nSlope  = 0;
    fp.fFreq   = s.bandFreq[b];
    fp.fFreq2  = s.bandFreq[b];
    // ВАЖНО: fGain в lsp-dsp-units — ЛИНЕЙНАЯ амплитуда, не dB.
    fp.fGain   = dbLin(s.bandGain[b]);
    fp.fQuality= s.bandQ[b];
    s.eq->limit_params(static_cast<size_t>(b), &fp);
    s.eq->set_params(static_cast<size_t>(b), &fp);
}

void pushAll(State& s) {
    for (int b = 0; b < kBands; ++b) pushBand(s, b);
}

bool init(void* st, int sr) {
    auto& s = *static_cast<State*>(st);
    new (st) State();   // инициализаторы членов без конструктора не выполняются
    s.sr = sr > 0 ? sr : 48000;
    ::lsp::dsp::init();
    s.eq = new (std::nothrow) ::lsp::dspu::Equalizer();
    if (!s.eq) return false;
    s.eq->construct();
    // 16 полос, IIR-режим (без FIR-задержки), fir_rank 0 — не нужен.
    if (!s.eq->init(static_cast<size_t>(kBands), 0)) return false;
    s.eq->set_mode(::lsp::dspu::EQM_IIR);
    s.eq->set_sample_rate(static_cast<size_t>(s.sr));
    s.cap = 4096;
    s.buf = new (std::nothrow) float[s.cap];
    if (!s.buf) return false;
    std::memset(s.buf, 0, sizeof(float) * s.cap);
    defaultBands(s);
    pushAll(s);
    return true;
}

void set(void* st, const float* v, bool) {
    auto& s = *static_cast<State*>(st);
    for (int b = 0; b < kBands; ++b) {
        s.bandType[b] = static_cast<int>(std::clamp(v[band(b, BF_TYPE)], 0.f, float(BT_COUNT - 1)) + 0.5f);
        s.bandFreq[b] = std::clamp(v[band(b, BF_FREQ)], 20.f, 20000.f);
        s.bandGain[b] = std::clamp(v[band(b, BF_GAIN)], -24.f, 24.f);
        s.bandQ[b]    = std::clamp(v[band(b, BF_Q)], 0.1f, 100.f);
    }
    s.inDb  = std::clamp(v[kInputGain], -80.f, 60.f);
    s.outDb = std::clamp(v[kOutputGain], -80.f, 60.f);
    s.dryDb = std::clamp(v[kDry], -80.f, 20.f);
    s.wetDb = std::clamp(v[kWet], -80.f, 20.f);
    if (s.eq) pushAll(s);
}

void destroy(void* st) {
    auto& s = *static_cast<State*>(st);
    delete[] s.buf; s.buf = nullptr;
    if (s.eq) { s.eq->destroy(); delete s.eq; s.eq = nullptr; }
}

void reset(void* st) {
    auto& s = *static_cast<State*>(st);
    if (s.eq) { s.eq->destroy(); s.eq->construct();
        s.eq->init(static_cast<size_t>(kBands), 0);
        s.eq->set_mode(::lsp::dspu::EQM_IIR);
        s.eq->set_sample_rate(static_cast<size_t>(s.sr));
        pushAll(s); }
}

void process(void* st, float* L, float* R, PFrames frames, const ScParams&) {
    auto& s = *static_cast<State*>(st);
    if (!s.eq) return;
    const int n = static_cast<int>(frames);
    if (n > s.cap) return;

    const float inGain = dbLin(s.inDb);
    const float gOut   = dbLin(s.outDb);
    const float wet    = dbLin(s.wetDb);
    const float dry    = dbLin(s.dryDb);

    // L канал: in → EQ → mix(out).
    for (int i = 0; i < n; ++i) s.buf[i] = L[i] * inGain;
    s.eq->process(s.buf, s.buf, static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) L[i] = L[i] * inGain * dry + s.buf[i] * gOut * wet;
    // R канал — ТОЛЬКО если буфер отдельный. В mono (processMono передаёт тот
    // же буфер как L и R) второй проход обработал бы УЖЕ обработанный сигнал
    // (двойной фильтр → нестабильность у низа/двойная АЧХ).
    if (R != L) {
        for (int i = 0; i < n; ++i) s.buf[i] = R[i] * inGain;
        s.eq->process(s.buf, s.buf, static_cast<size_t>(n));
        for (int i = 0; i < n; ++i) R[i] = R[i] * inGain * dry + s.buf[i] * gOut * wet;
    }

    // Meter: пик выхода (для индикации).
    float pk = 0.f;
    for (int i = 0; i < n; ++i) pk = std::max(pk, std::max(std::fabs(L[i]), std::fabs(R[i])));
    s.meters[0] = pk > 1e-9f ? 20.f * std::log10(pk) : -120.f;
}

int latency(const void*) { return 0; }   // EQM_IIR — без задержки.

float meter(const void* st, int idx) {
    const auto& s = *static_cast<const State*>(st);
    return idx == 0 ? s.meters[0] : 0.f;
}

void processMono(void* st, float* buf, PFrames frames, const ScParams& sc) {
    process(st, buf, buf, frames, sc);
}

// ---- График АЧХ (freq-response) ----
// kind=0: по оси Y — усиление в dB на логарифмической сетке 20..20000 Гц.
bool plot(const void* st, int idx, float* out, int count) {
    auto& s = *const_cast<State*>(static_cast<const State*>(st));
    if (!s.eq || idx != 0 || count <= 0) return false;
    // Частотная сетка — логарифмическая, как в LSP UI.
    thread_local std::vector<float> freqs, cplx;
    freqs.resize(static_cast<size_t>(count));
    cplx.resize(static_cast<size_t>(count) * 2);
    const float f0 = 20.f, f1 = 20000.f;
    for (int i = 0; i < count; ++i) {
        const float t = static_cast<float>(i) / (count - 1);
        freqs[i] = f0 * std::pow(f1 / f0, t);
    }
    // Комплексная АЧХ целиком: cplx[2i]=re, cplx[2i+1]=im.
    s.eq->freq_chart(cplx.data(), freqs.data(), static_cast<size_t>(count));
    for (int i = 0; i < count; ++i) {
        const float re = cplx[2 * i], im = cplx[2 * i + 1];
        const float mag = std::sqrt(re * re + im * im);
        out[i] = mag > 1e-9f ? 20.f * std::log10(mag) : -120.f;
    }
    return true;
}

// ---- Описания параметров ----
// 16 полос × 4 поля + 4 глобальных. Массив строится один раз (static).
const ParamDesc* buildParams() {
    static ParamDesc arr[kNumParams];
    static bool built = false;
    if (built) return arr;
    // Имена полей полосы.
    static const char* fieldName[kBandFields] = { "type", "freq", "gain", "q" };
    static char names[kBands * kBandFields][24];
    int i = 0;
    for (int b = 0; b < kBands; ++b) {
        for (int f = 0; f < kBandFields; ++f) {
            std::snprintf(names[b * kBandFields + f], sizeof(names[0]), "band%d_%s", b + 1, fieldName[f]);
            ParamDesc p;
            p.name = names[b * kBandFields + f];
            switch (f) {
                case BF_TYPE: p.min = 0;   p.max = float(BT_COUNT - 1); p.def = 0;      p.log = 0; p.kind = 1; p.unit = "";   p.desc = "Тип полосы эквалайзера (Peak/Shelf/.../Off)"; break;
                case BF_FREQ: p.min = 20;  p.max = 20000;               p.def = 1000;   p.log = 1; p.kind = 0; p.unit = "Hz"; p.desc = "Частота полосы"; break;
                case BF_GAIN: p.min = -24; p.max = 24;                  p.def = 0;      p.log = 0; p.kind = 0; p.unit = "dB"; p.desc = "Усиление/ослабление полосы"; break;
                default:      p.min = 0.1f;p.max = 100;                 p.def = 0.707f; p.log = 1; p.kind = 0; p.unit = "";   p.desc = "Добротность Q: ширина полосы (уже при росте)"; break;
            }
            arr[i++] = p;
        }
    }
    ParamDesc pg;
    pg.name = "input_gain";  pg.min = -80; pg.max = 60;  pg.def = 0;   pg.log = 0; pg.kind = 0; pg.unit = "dB"; pg.desc = "Входной гейн эквалайзера"; arr[i++] = pg;
    pg.name = "output_gain"; pg.min = -80; pg.max = 60;  pg.def = 0;   pg.log = 0; pg.kind = 0; pg.unit = "dB"; pg.desc = "Выходной гейн эквалайзера"; arr[i++] = pg;
    pg.name = "dry";         pg.min = -80; pg.max = 20;  pg.def = -80; pg.log = 0; pg.kind = 0; pg.unit = "dB"; pg.desc = "Уровень сухого сигнала"; arr[i++] = pg;
    pg.name = "wet";         pg.min = -80; pg.max = 20;  pg.def = 0;   pg.log = 0; pg.kind = 0; pg.unit = "dB"; pg.desc = "Уровень обработанного сигнала"; arr[i++] = pg;
    built = true;
    return arr;
}

const MeterDesc kMeters[1] = { { "output", "dB" } };
const PlotDesc kPlots[1] = { { "Frequency Response", 0 /*freq-response*/, 20.f, 20000.f, 256 } };

const KernelDesc kDesc = [] {
    KernelDesc d{};
    d.type = "lspeq16";
    d.n_params = kNumParams;
    d.n_meters = 1;
    d.state_bytes = static_cast<uint32_t>(sizeof(State));
    d.params = buildParams();
    d.meters = kMeters;
    d.init = &init; d.reset = &reset; d.set = &set; d.process = &process;
    d.processMono = &processMono; d.latency = &latency; d.meter = &meter; d.destroy = &destroy;
    d.n_plots = 1; d.plots = kPlots; d.plot = &plot; d.capture = nullptr;
    return d;
}();

} // namespace

const KernelDesc* lspEqDesc() { return &kDesc; }

} // namespace mixg::dsp

#else  // !MIXG_HAVE_LSP_DSP
namespace mixg::dsp { const KernelDesc* lspEqDesc() { return nullptr; } }
#endif
