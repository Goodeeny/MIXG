// MIX.G — native-ядро LSP Graphic Equalizer x32 (реализация поверх lsp-dsp-units).
#include "dsp/LspGraphicEq.h"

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

using namespace lspgeqparam;

inline float dbLin(float db) { return std::pow(10.f, db * 0.05f); }

struct State {
    int sr = 48000;
    ::lsp::dspu::Equalizer* eq = nullptr;

    float bandGain[kBands] = {0.f};
    float bandFreq[kBands];   // ISO-частоты (заполняются в init)
    float bandQ = 4.3f;      // ~1/3 октавы (ISO). Узкие колоколы, чтобы
                             // кривая АЧХ повторяла профиль ползунков, а не
                             // сливалась в бесформенную волну.

    float inDb = 0, outDb = 0, dryDb = -80, wetDb = 0;

    float* buf = nullptr;
    int    cap = 0;
    float meters[1] = {0.f};
};

// 32 ISO-частоты лог-сеткой 20..20000 Гц.
void fillFreqs(State& s) {
    for (int b = 0; b < kBands; ++b) {
        const float t = static_cast<float>(b) / (kBands - 1);
        s.bandFreq[b] = 20.f * std::pow(1000.f, t);   // 20*1000^1 = 20000
    }
}

void pushBand(State& s, int b) {
    ::lsp::dspu::filter_params_t fp;
    fp.nType   = static_cast<uint32_t>(lsp::dspu::FLT_DR_APO_PEAKING);
    fp.nSlope  = 0;
    fp.fFreq   = s.bandFreq[b];
    fp.fFreq2  = s.bandFreq[b];
    fp.fGain   = dbLin(s.bandGain[b]);   // лин. амплитуда!
    fp.fQuality= s.bandQ;
    s.eq->limit_params(static_cast<size_t>(b), &fp);
    s.eq->set_params(static_cast<size_t>(b), &fp);
}

void pushAll(State& s) { for (int b = 0; b < kBands; ++b) pushBand(s, b); }

bool init(void* st, int sr) {
    auto& s = *static_cast<State*>(st);
    // ВАЖНО: движок даёт сырую память (state_bytes); без placement-new
    // инициализаторы членов State (=4.3f и т.п.) НЕ выполняются → bandQ=0
    // → сверхширокая полоса. Конструируем State явно.
    new (st) State();
    s.sr = sr > 0 ? sr : 48000;
    ::lsp::dsp::init();
    fillFreqs(s);
    s.eq = new (std::nothrow) ::lsp::dspu::Equalizer();
    if (!s.eq) return false;
    s.eq->construct();
    if (!s.eq->init(static_cast<size_t>(kBands), 0)) return false;
    s.eq->set_mode(::lsp::dspu::EQM_IIR);
    s.eq->set_sample_rate(static_cast<size_t>(s.sr));
    s.cap = 4096;
    s.buf = new (std::nothrow) float[s.cap];
    if (!s.buf) return false;
    std::memset(s.buf, 0, sizeof(float) * s.cap);
    pushAll(s);
    return true;
}

void set(void* st, const float* v, bool) {
    auto& s = *static_cast<State*>(st);
    for (int b = 0; b < kBands; ++b)
        s.bandGain[b] = std::clamp(v[b], -24.f, 24.f);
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

    for (int i = 0; i < n; ++i) s.buf[i] = L[i] * inGain;
    s.eq->process(s.buf, s.buf, static_cast<size_t>(n));

    // RT-ЗАЩИТА ОТ НЕСТАБИЛЬНОСТИ IIR: крайне низкая частота (20 Гц) при
    // высоком Q и большом бусте даёт полюса у/за единичной окружностью —
    // фильтр численно расходится (1e25→inf→NaN) и надолго глушит канал.
    // Если видим NaN/Inf или взрывную величину — пропускаем блок и
    // сбрасываем память фильтров, чтобы плагин восстановился.
    bool bad = false;
    for (int i = 0; i < n; ++i) {
        const float x = s.buf[i];
        if (!(x == x) || std::fabs(x) > 1e6f) { bad = true; break; }
    }
    if (bad) {
        s.eq->reset();
        for (int i = 0; i < n; ++i) { L[i] = 0.f; if (R != L) R[i] = 0.f; }
        s.meters[0] = -120.f;
        return;
    }

    for (int i = 0; i < n; ++i) L[i] = L[i] * inGain * dry + s.buf[i] * gOut * wet;

    // ВАЖНО: при mono-обработке (processMono передаёт один и тот же буфер как
    // L и R) второй проход обработал бы УЖЕ обработанный сигнал (двойной
    // фильтр = +6дБ/окт лишнего и нестабильность у 20 Гц). Поэтому R гоним
    // ТОЛЬКО если это отдельный буфер.
    if (R != L) {
        for (int i = 0; i < n; ++i) s.buf[i] = R[i] * inGain;
        s.eq->process(s.buf, s.buf, static_cast<size_t>(n));
        bool badR = false;
        for (int i = 0; i < n; ++i) { const float x = s.buf[i]; if (!(x == x) || std::fabs(x) > 1e6f) { badR = true; break; } }
        if (badR) { s.eq->reset(); for (int i = 0; i < n; ++i) R[i] = 0.f; s.meters[0] = -120.f; return; }
        for (int i = 0; i < n; ++i) R[i] = R[i] * inGain * dry + s.buf[i] * gOut * wet;
    }

    float pk = 0.f;
    for (int i = 0; i < n; ++i) pk = std::max(pk, std::max(std::fabs(L[i]), std::fabs(R[i])));
    s.meters[0] = pk > 1e-9f ? 20.f * std::log10(pk) : -120.f;
}

int latency(const void*) { return 0; }

float meter(const void* st, int idx) {
    const auto& s = *static_cast<const State*>(st);
    return idx == 0 ? s.meters[0] : 0.f;
}

void processMono(void* st, float* buf, PFrames frames, const ScParams& sc) {
    process(st, buf, buf, frames, sc);
}

bool plot(const void* st, int idx, float* out, int count) {
    auto& s = *const_cast<State*>(static_cast<const State*>(st));
    if (!s.eq || idx != 0 || count <= 0) return false;
    thread_local std::vector<float> freqs, cplx;
    freqs.resize(static_cast<size_t>(count));
    cplx.resize(static_cast<size_t>(count) * 2);
    const float f0 = 20.f, f1 = 20000.f;
    for (int i = 0; i < count; ++i) {
        const float t = static_cast<float>(i) / (count - 1);
        freqs[i] = f0 * std::pow(f1 / f0, t);
    }
    s.eq->freq_chart(cplx.data(), freqs.data(), static_cast<size_t>(count));
    for (int i = 0; i < count; ++i) {
        const float re = cplx[2 * i], im = cplx[2 * i + 1];
        const float mag = std::sqrt(re * re + im * im);
        out[i] = mag > 1e-9f ? 20.f * std::log10(mag) : -120.f;
    }
    return true;
}

// ---- Описания параметров (32 гейна + 4 глобальных) ----
const ParamDesc* buildParams() {
    static ParamDesc arr[kNumParams];
    static char names[kBands][16];
    static bool built = false;
    if (built) return arr;
    int i = 0;
    for (int b = 0; b < kBands; ++b) {
        std::snprintf(names[b], sizeof(names[0]), "gain%d", b + 1);
        ParamDesc p;
        p.name = names[b];
        p.min = -24; p.max = 24; p.def = 0; p.log = 0; p.kind = 0; p.unit = "dB";
        p.desc = "Усиление полосы графического эквалайзера (ISO 1/3 октавы)";
        arr[i++] = p;
    }
    ParamDesc pg;
    pg.name = "input_gain";  pg.min = -80; pg.max = 60;  pg.def = 0;   pg.log = 0; pg.kind = 0; pg.unit = "dB"; pg.desc = "Входной гейн"; arr[i++] = pg;
    pg.name = "output_gain"; pg.min = -80; pg.max = 60;  pg.def = 0;   pg.log = 0; pg.kind = 0; pg.unit = "dB"; pg.desc = "Выходной гейн"; arr[i++] = pg;
    pg.name = "dry";         pg.min = -80; pg.max = 20;  pg.def = -80; pg.log = 0; pg.kind = 0; pg.unit = "dB"; pg.desc = "Уровень сухого сигнала"; arr[i++] = pg;
    pg.name = "wet";         pg.min = -80; pg.max = 20;  pg.def = 0;   pg.log = 0; pg.kind = 0; pg.unit = "dB"; pg.desc = "Уровень обработанного сигнала"; arr[i++] = pg;
    built = true;
    return arr;
}

const MeterDesc kMeters[1] = { { "output", "dB" } };
const PlotDesc kPlots[1] = { { "Frequency Response", 0 /*freq-response*/, 20.f, 20000.f, 256 } };

const KernelDesc kDesc = [] {
    KernelDesc d{};
    d.type = "lspgeq32";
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

const KernelDesc* lspGraphicEqDesc() { return &kDesc; }

} // namespace mixg::dsp

#else  // !MIXG_HAVE_LSP_DSP
namespace mixg::dsp { const KernelDesc* lspGraphicEqDesc() { return nullptr; } }
#endif
