// MIX.G — native-ядро: Dragonfly Plate Reverb.
// Оборачивает ПОРТИРОВАННЫЙ исходник Dragonfly Plate (plugins/dragonfly/plate/
// DSP.cpp, GPL-3+) как наш KernelDesc. Логика DSP не изменена.
#include "dsp/DragonflyPlate.h"

#include "DSP.hpp"

#include <cstdio>
#include <new>

namespace mixg::dsp {
namespace {

using namespace dfplate;

struct State {
    DragonflyReverbDSP* dsp = nullptr;
};

bool init(void* st, int sr) {
    auto& s = *static_cast<State*>(st);
    new (st) State();
    s.dsp = new (std::nothrow) DragonflyReverbDSP(sr > 0 ? sr : 48000);
    return s.dsp != nullptr;
}

void set(void* st, const float* v, bool) {
    auto& s = *static_cast<State*>(st);
    if (!s.dsp) return;
    for (uint32_t i = 0; i < static_cast<uint32_t>(kNumParams); ++i)
        s.dsp->setParameterValue(i, v[i]);
}

void reset(void* st) { auto& s = *static_cast<State*>(st); if (s.dsp) s.dsp->mute(); }

void destroy(void* st) { auto& s = *static_cast<State*>(st); delete s.dsp; s.dsp = nullptr; }

void process(void* st, float* L, float* R, PFrames frames, const ScParams&) {
    auto& s = *static_cast<State*>(st);
    if (!s.dsp) return;
    const uint32_t n = static_cast<uint32_t>(frames);
    const bool stereo = (R != L);
    thread_local float inL[4096], inR[4096], outL[4096], outR[4096];
    if (n > 4096) return;
    for (uint32_t i = 0; i < n; ++i) { inL[i] = L[i]; inR[i] = stereo ? R[i] : L[i]; }
    const float* in[2] = { inL, inR };
    float* out[2] = { outL, outR };
    s.dsp->run(in, out, n);
    for (uint32_t i = 0; i < n; ++i) {
        L[i] = outL[i];
        if (stereo) R[i] = outR[i];
    }
}

void processMono(void* st, float* buf, PFrames frames, const ScParams& sc) { process(st, buf, buf, frames, sc); }
int latency(const void*) { return 0; }
float meter(const void*, int) { return 0.f; }

const ParamDesc kParams[kNumParams] = {
    { "dry",        0,   100,  80,  0,0,"%",   "Сухой сигнал" },
    { "wet",        0,   100,  20,  0,0,"%",   "Уровень реверба" },
    { "algorithm",  0,     2,   1,  1,0,"",    "Алгоритм (0 NRev, 1 NRevB, 2 STRev)" },
    { "width",      50,  150, 100,  0,0,"%",   "Стерео-ширина" },
    { "predelay",   0,   100,   0,  0,1,"ms",  "Пре-дилей" },
    { "decay",      0.1f, 10, 0.4f, 0,1,"s",   "Время затухания" },
    { "low_cut",    0,   200, 200,  0,1,"Hz",  "ФВЧ входа" },
    { "high_cut",   1000,16000,16000,0,1,"Hz", "ФНЧ входа" },
    { "damp",       1000,16000,13000,0,1,"Hz", "Демпфирование" },
};

const KernelDesc kDesc = [] {
    KernelDesc d{};
    d.type = "dfplate";
    d.n_params = kNumParams; d.n_meters = 0;
    d.state_bytes = static_cast<uint32_t>(sizeof(State));
    d.params = kParams; d.meters = nullptr;
    d.init=&init; d.reset=&reset; d.set=&set; d.process=&process; d.processMono=&processMono;
    d.latency=&latency; d.meter=&meter; d.destroy=&destroy;
    d.n_plots=0; d.plots=nullptr; d.plot=nullptr; d.capture=nullptr;
    return d;
}();

} // namespace
const KernelDesc* dfPlateDesc() { return &kDesc; }
} // namespace mixg::dsp
