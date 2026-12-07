// MIX.G — native-ядро Dragonfly Early Reflections (порт DSP.cpp).
#include "dsp/DragonflyEarly.h"

#include "freeverb/earlyref.hpp"

#include <cmath>
#include <cstring>
#include <new>

namespace mixg::dsp {
namespace {

using namespace dfearly;

// freeverb earlyref numeric programs для позиций 0..7.
static const int kProgramNum[8] = { 2, 18, 0, 19, 1, 13, 14, 21 };
// dry, wet, program, size, width, lowcut, highcut
static const float kDefault[] = { 80.f, 20.f, 2.f, 20.f, 100.f, 50.f, 10000.f };

static const uint32_t BUFFER_SIZE = 256;

struct State {
    int sr = 48000;
    float oldP[kNumParams], newP[kNumParams];
    float dryLevel = 0, wetLevel = 0;
    ::fv3::earlyref_f model;
    float in[2][BUFFER_SIZE], out[2][BUFFER_SIZE];
};

bool init(void* st, int sr) {
    auto& s = *static_cast<State*>(st);
    new (st) State();
    s.sr = sr > 0 ? sr : 48000;
    for (int i = 0; i < kNumParams; ++i) { s.newP[i] = kDefault[i]; s.oldP[i] = -1.f; }
    s.model.setMuteOnChange(false);
    s.model.setdryr(0);
    s.model.setwet(0);
    s.model.setwidth(0.8f);
    s.model.setLRDelay(0.3f);
    s.model.setLRCrossApFreq(750, 4);
    s.model.setDiffusionApFreq(150, 4);
    s.model.setSampleRate(static_cast<double>(s.sr));
    return true;
}

void set(void* st, const float* v, bool) {
    auto& s = *static_cast<State*>(st);
    for (int i = 0; i < kNumParams; ++i) s.newP[i] = v[i];
}
void destroy(void* st) { (void)st; }
void reset(void* st) { static_cast<State*>(st)->model.mute(); }

void process(void* st, float* L, float* R, PFrames frames, const ScParams&) {
    auto& s = *static_cast<State*>(st);
    const uint32_t n = static_cast<uint32_t>(frames);
    const bool stereo = (R != L);

    for (uint32_t i = 0; i < kNumParams; ++i) {
        if (s.oldP[i] != s.newP[i]) {
            s.oldP[i] = s.newP[i];
            float value = s.newP[i];
            switch (i) {
                case kDry:     s.dryLevel = value / 100.f; break;
                case kWet:     s.wetLevel = value / 100.f; break;
                case kSize:    s.model.setRSFactor(value / 10.f); break;
                case kWidth:   s.model.setwidth(value / 100.f); break;
                case kLowCut:  s.model.setoutputhpf(value); break;
                case kHighCut: s.model.setoutputlpf(value); break;
            }
            if (i == kProgram) {
                int pi = static_cast<int>(value + 0.5f);
                if (pi < 0) pi = 0; if (pi > 7) pi = 7;
                s.model.loadPresetReflection(kProgramNum[pi]);
            }
        }
    }

    for (uint32_t off = 0; off < n; off += BUFFER_SIZE) {
        uint32_t bf = (n - off < BUFFER_SIZE) ? (n - off) : BUFFER_SIZE;
        for (uint32_t i = 0; i < bf; ++i) {
            s.in[0][i] = L[off + i];
            s.in[1][i] = stereo ? R[off + i] : L[off + i];
        }
        s.model.processreplace(s.in[0], s.in[1], s.out[0], s.out[1], static_cast<long>(bf));
        for (uint32_t i = 0; i < bf; ++i) {
            const float inL = L[off + i], inR = stereo ? R[off + i] : inL;
            L[off + i] = s.dryLevel * inL + s.wetLevel * s.out[0][i];
            if (stereo) R[off + i] = s.dryLevel * inR + s.wetLevel * s.out[1][i];
        }
    }
}

void processMono(void* st, float* buf, PFrames frames, const ScParams& sc) { process(st, buf, buf, frames, sc); }
int latency(const void*) { return 0; }
float meter(const void*, int) { return 0.f; }

const ParamDesc kParams[kNumParams] = {
    { "dry",      0,   100,  80, 0,0,"%",  "Сухой сигнал" },
    { "wet",      0,   100,  20, 0,0,"%",  "Уровень отражений" },
    { "program",  0,     7,   2, 1,0,"",   "Программа отражений (0..7)" },
    { "size",     10,   60,  20, 0,0,"m",  "Размер помещения" },
    { "width",    50,  150, 100, 0,0,"%",  "Стерео-ширина" },
    { "low_cut",  0,   200,  50, 0,1,"Hz", "ФВЧ" },
    { "high_cut", 1000,16000,10000,0,1,"Hz","ФНЧ" },
};

const KernelDesc kDesc = [] {
    KernelDesc d{};
    d.type = "dfearly";
    d.n_params = kNumParams; d.n_meters = 0;
    d.state_bytes = static_cast<uint32_t>(sizeof(State));
    d.params = kParams; d.meters = nullptr;
    d.init=&init; d.reset=&reset; d.set=&set; d.process=&process; d.processMono=&processMono;
    d.latency=&latency; d.meter=&meter; d.destroy=&destroy;
    d.n_plots=0; d.plots=nullptr; d.plot=nullptr; d.capture=nullptr;
    return d;
}();

} // namespace
const KernelDesc* dfEarlyDesc() { return &kDesc; }
} // namespace mixg::dsp
