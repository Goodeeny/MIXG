// MIX.G — native-ядро Dragonfly Room Reverb (порт DSP.cpp из dragonfly-reverb).
#include "dsp/DragonflyRoom.h"

#include "freeverb/earlyref.hpp"
#include "freeverb/progenitor2.hpp"
#include "freeverb/efilter.hpp"

#include <cmath>
#include <cstring>
#include <new>

namespace mixg::dsp {
namespace {

using namespace dfroom;

// bank1 "Medium Rooms" preset1 "Medium Clear Room".
static const float kDefault[] = {
    80, 10, 20, 20, 12, 100, 8, 0.4f, 70, 0.8f, 40, 16000, 10000, 9400, 50, 600, 4
};

static const uint32_t BUFFER_SIZE = 256;

struct State {
    int sr = 48000;
    float oldP[kNumParams], newP[kNumParams];
    float dryLevel = 0, earlyLevel = 0, early_send = 0, lateLevel = 0;

    ::fv3::iir_1st_f inLpf0, inLpf1, inHpf0, inHpf1;
    ::fv3::earlyref_f early;
    ::fv3::progenitor2_f late;

    float filt[2][BUFFER_SIZE];
    float earlyOut[2][BUFFER_SIZE];
    float lateIn[2][BUFFER_SIZE];
    float lateOut[2][BUFFER_SIZE];

    // прочитать значение параметра (для пересчёта bassboost)
    float p(int i) const { return newP[i]; }
};

void setInputLPF(State& s, float freq) {
    freq = std::max(10.f, std::min(freq, static_cast<float>(s.sr) * 0.49f));
    s.inLpf0.setLPF_BW(freq, s.sr);
    s.inLpf1.setLPF_BW(freq, s.sr);
}
void setInputHPF(State& s, float freq) {
    freq = std::max(10.f, std::min(freq, static_cast<float>(s.sr) * 0.49f));
    s.inHpf0.setHPF_BW(freq, s.sr);
    s.inHpf1.setHPF_BW(freq, s.sr);
}

bool init(void* st, int sr) {
    auto& s = *static_cast<State*>(st);
    new (st) State();
    s.sr = sr > 0 ? sr : 48000;
    for (int i = 0; i < kNumParams; ++i) { s.newP[i] = kDefault[i]; s.oldP[i] = -1.f; }

    s.inLpf0.mute(); s.inLpf1.mute(); s.inHpf0.mute(); s.inHpf1.mute();

    s.early.loadPresetReflection(FV3_EARLYREF_PRESET_1);
    s.early.setMuteOnChange(false);
    s.early.setdryr(0);
    s.early.setwet(0);
    s.early.setwidth(0.8f);
    s.early.setLRDelay(0.3f);
    s.early.setLRCrossApFreq(750, 4);
    s.early.setDiffusionApFreq(150, 4);
    s.early.setSampleRate(static_cast<double>(s.sr));
    s.early_send = 0.20f;

    s.late.setMuteOnChange(false);
    s.late.setwet(0);
    s.late.setdryr(0);
    s.late.setwidth(1.0f);
    s.late.setSampleRate(static_cast<double>(s.sr));
    return true;
}

void set(void* st, const float* v, bool) {
    auto& s = *static_cast<State*>(st);
    for (int i = 0; i < kNumParams; ++i) s.newP[i] = v[i];
}

void destroy(void* st) { (void)st; }
void reset(void* st) {
    auto& s = *static_cast<State*>(st);
    s.early.mute();
    s.late.mute();
}

void process(void* st, float* L, float* R, PFrames frames, const ScParams&) {
    auto& s = *static_cast<State*>(st);
    const uint32_t n = static_cast<uint32_t>(frames);
    const bool stereo = (R != L);

    for (uint32_t i = 0; i < kNumParams; ++i) {
        if (s.oldP[i] != s.newP[i]) {
            s.oldP[i] = s.newP[i];
            float value = s.newP[i];
            switch (i) {
                case kDry:       s.dryLevel = value / 100.f; break;
                case kEarly:     s.earlyLevel = value / 100.f; break;
                case kEarlySend: s.early_send = value / 100.f; break;
                case kLate:      s.lateLevel = value / 100.f; break;
                case kSize:
                    s.early.setRSFactor(value / 10.f);
                    s.late.setRSFactor(value / 10.f);
                    s.late.setbassboost(s.p(kBoost) / 20.f / std::pow(s.p(kDecay), 1.5f) * (s.p(kSize) / 10.f));
                    break;
                case kWidth:
                    s.early.setwidth(value / 120.f);
                    s.late.setwidth(value / 100.f);
                    break;
                case kPredelay:
                    if (value < 0.1f) value = 0.1f;
                    s.late.setPreDelay(value);
                    break;
                case kDecay:
                    s.late.setrt60(value);
                    s.late.setbassboost(s.p(kBoost) / 20.f / std::pow(s.p(kDecay), 1.5f) * (s.p(kSize) / 10.f));
                    break;
                case kDiffuse:
                    s.late.setidiffusion1(value / 120.f);
                    s.late.setodiffusion1(value / 120.f);
                    break;
                case kSpin:
                    s.late.setspin(value);
                    s.late.setspin2(std::sqrt(std::max(0.f, 100.f - (10.f - value) * (10.f - value))) / 2.f);
                    break;
                case kWander:
                    s.late.setwander(value / 200.f + 0.1f);
                    s.late.setwander2(value / 200.f + 0.1f);
                    break;
                case kInHighCut:  setInputLPF(s, value); break;
                case kEarlyDamp:  s.early.setoutputlpf(value); break;
                case kLateDamp:   s.late.setdamp(value); s.late.setoutputdamp(value); break;
                case kBoost:
                    s.late.setbassboost(value / 20.f / std::pow(s.p(kDecay), 1.5f) * (s.p(kSize) / 10.f));
                    break;
                case kBoostLPF:   s.late.setdamp2(s.p(kBoostLPF)); break;
                case kInLowCut:   setInputHPF(s, value); break;
            }
        }
    }

    float inL[BUFFER_SIZE], inR[BUFFER_SIZE];
    for (uint32_t off = 0; off < n; off += BUFFER_SIZE) {
        uint32_t bf = (n - off < BUFFER_SIZE) ? (n - off) : BUFFER_SIZE;
        for (uint32_t i = 0; i < bf; ++i) {
            inL[i] = L[off + i];
            inR[i] = stereo ? R[off + i] : L[off + i];
            s.filt[0][i] = s.inLpf0.process(s.inHpf0.process(inL[i]));
            s.filt[1][i] = s.inLpf1.process(s.inHpf1.process(inR[i]));
        }
        s.early.processreplace(s.filt[0], s.filt[1], s.earlyOut[0], s.earlyOut[1], static_cast<long>(bf));
        for (uint32_t i = 0; i < bf; ++i) {
            s.lateIn[0][i] = s.early_send * s.earlyOut[0][i] + s.filt[0][i];
            s.lateIn[1][i] = s.early_send * s.earlyOut[1][i] + s.filt[1][i];
        }
        s.late.processreplace(s.lateIn[0], s.lateIn[1], s.lateOut[0], s.lateOut[1], static_cast<long>(bf));
        for (uint32_t i = 0; i < bf; ++i) {
            float oL = s.dryLevel * inL[i];
            float oR = s.dryLevel * inR[i];
            if (s.earlyLevel > 0.f) { oL += s.earlyLevel * s.earlyOut[0][i]; oR += s.earlyLevel * s.earlyOut[1][i]; }
            if (s.lateLevel > 0.f)  { oL += s.lateLevel  * s.lateOut[0][i];  oR += s.lateLevel  * s.lateOut[1][i]; }
            L[off + i] = oL;
            if (stereo) R[off + i] = oR;
        }
    }
}

void processMono(void* st, float* buf, PFrames frames, const ScParams& sc) { process(st, buf, buf, frames, sc); }
int latency(const void*) { return 0; }
float meter(const void*, int) { return 0.f; }

const ParamDesc kParams[kNumParams] = {
    { "dry",        0,   100,  80,  0,0,"%",  "Сухой сигнал" },
    { "early",      0,   100,  10,  0,0,"%",  "Уровень ранних отражений" },
    { "early_send", 0,   100,  20,  0,0,"%",  "Посыл ранних в хвост" },
    { "late",       0,   100,  20,  0,0,"%",  "Уровень хвоста" },
    { "size",       8,    32,  12,  0,0,"m",  "Размер комнаты" },
    { "width",      50,  150, 100,  0,0,"%",  "Стерео-ширина" },
    { "predelay",   0,   100,   8,  0,1,"ms", "Пре-дилей" },
    { "decay",      0.1f, 10, 0.4f, 0,1,"s",  "Время затухания" },
    { "diffuse",    0,   100,  70,  0,0,"%",  "Диффузия" },
    { "spin",       0,     5, 0.8f, 0,0,"Hz", "Скорость модуляции" },
    { "wander",     0,   100,  40,  0,0,"%",  "Глубина модуляции" },
    { "in_high_cut",1000,16000,16000,0,1,"Hz","ФНЧ входа" },
    { "early_damp", 1000,16000,10000,0,1,"Hz","Демпфирование ранних" },
    { "late_damp",  1000,16000,9400,0,1,"Hz", "Демпфирование хвоста" },
    { "low_boost",  0,   100,  50,  0,0,"%",  "Низкочастотный буст" },
    { "boost_freq", 50, 1050, 600,  0,1,"Hz", "Частота буста" },
    { "in_low_cut", 0,   200,   4,  0,1,"Hz", "ФВЧ входа" },
};

const KernelDesc kDesc = [] {
    KernelDesc d{};
    d.type = "dfroom";
    d.n_params = kNumParams; d.n_meters = 0;
    d.state_bytes = static_cast<uint32_t>(sizeof(State));
    d.params = kParams; d.meters = nullptr;
    d.init=&init; d.reset=&reset; d.set=&set; d.process=&process; d.processMono=&processMono;
    d.latency=&latency; d.meter=&meter; d.destroy=&destroy;
    d.n_plots=0; d.plots=nullptr; d.plot=nullptr; d.capture=nullptr;
    return d;
}();

} // namespace
const KernelDesc* dfRoomDesc() { return &kDesc; }
} // namespace mixg::dsp
