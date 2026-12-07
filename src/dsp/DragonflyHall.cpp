// MIX.G — native-ядро Dragonfly Hall Reverb (порт DSP.cpp из dragonfly-reverb).
//
// Источник: plugins/dragonfly-hall-reverb/DSP.cpp (GPL-3+, Michael Willis /
// Rob van den Berg; freeverb — Teru Kamogashira). Логика run() и маппинг
// параметров сохранены 1:1. DPF-обвязка убрана — это наш KernelDesc.
#include "dsp/DragonflyHall.h"

#include "freeverb/earlyref.hpp"
#include "freeverb/zrev2.hpp"

#include <cmath>
#include <cstring>
#include <new>

namespace mixg::dsp {
namespace {

using namespace dfhall;

// Пресет по умолчанию (bank 2 "Small Halls", preset 1 "Small Clear Hall").
static const float kDefault[] = {
    80.0f, 10.0f, 20.0f, 24.0f, 100.0f, 4.0f, 90.0f, 4.0f, 500.0f,
    1.30f, 7600.0f, 5500.0f, 0.50f, 3.3f, 15.0f, 1.3f, 20.0f, 15.0f
};

static const uint32_t BUFFER_SIZE = 256;

struct State {
    int   sr = 48000;
    float oldParams[kNumParams];
    float newParams[kNumParams];

    float dryLevel = 0.f, earlyLevel = 0.f, early_send = 0.f, lateLevel = 0.f;

    ::fv3::earlyref_f early;
    ::fv3::zrev2_f    late;

    float earlyOut[2][BUFFER_SIZE];
    float lateIn[2][BUFFER_SIZE];
    float lateOut[2][BUFFER_SIZE];
};

void applyDefaults(State& s) {
    for (int i = 0; i < kNumParams; ++i) { s.newParams[i] = kDefault[i]; s.oldParams[i] = -1.f; }
}

bool init(void* st, int sr) {
    auto& s = *static_cast<State*>(st);
    new (st) State();
    s.sr = sr > 0 ? sr : 48000;
    applyDefaults(s);

    // Инициализация ранних отражений (как в DSP.cpp).
    s.early.loadPresetReflection(FV3_EARLYREF_PRESET_1);
    s.early.setMuteOnChange(false);
    s.early.setdryr(0);        // мьют сухого внутри early
    s.early.setwet(0);         // 0 dB
    s.early.setwidth(0.8);
    s.early.setLRDelay(0.3);
    s.early.setLRCrossApFreq(750, 4);
    s.early.setDiffusionApFreq(150, 4);
    s.early.setSampleRate(static_cast<double>(s.sr));
    s.early_send = 0.20f;

    // Хвост (zrev2 / progenitor2).
    s.late.setMuteOnChange(false);
    s.late.setwet(0);
    s.late.setdryr(0);
    s.late.setwidth(1.0);
    s.late.setSampleRate(static_cast<double>(s.sr));
    return true;
}

void set(void* st, const float* v, bool) {
    auto& s = *static_cast<State*>(st);
    for (int i = 0; i < kNumParams; ++i) s.newParams[i] = v[i];
}

void destroy(void* st) {
    auto& s = *static_cast<State*>(st);
    (void)s;
}

void reset(void* st) {
    // Сброс хвоста: у freeverb это mute() (обнуляет внутренние линии).
    auto& s = *static_cast<State*>(st);
    s.early.mute();
    s.late.mute();
}

// Точная копия run() из DSP.cpp (маппинг параметров + рендер).
void process(void* st, float* L, float* R, PFrames frames, const ScParams&) {
    auto& s = *static_cast<State*>(st);
    const uint32_t n = static_cast<uint32_t>(frames);

    // Применяем изменённые параметры (как в оригинале по oldParams!=newParams).
    for (uint32_t index = 0; index < kNumParams; ++index) {
        if (s.oldParams[index] != s.newParams[index]) {
            const float prev = s.oldParams[index];
            (void)prev;
            s.oldParams[index] = s.newParams[index];
            float value = s.newParams[index];
            switch (index) {
                case kDry:        s.dryLevel   = value / 100.0f; break;
                case kEarly:      s.earlyLevel = value / 100.0f; break;
                case kLate:       s.lateLevel  = value / 100.0f; break;
                case kSize:
                    s.early.setRSFactor(value / 10.0f);
                    s.late.setRSFactor(value / 80.0f);
                    break;
                case kWidth:
                    s.early.setwidth(value / 100.0f);
                    s.late.setwidth(value / 100.0f);
                    break;
                case kPredelay:
                    if (value < 0.1f) value = 0.1f;
                    s.late.setPreDelay(value);
                    break;
                case kDiffuse:
                    s.late.setidiffusion1(value / 140.0f);
                    s.late.setapfeedback(value / 140.0f);
                    break;
                case kLowCut:
                    s.early.setoutputhpf(value);
                    s.late.setoutputhpf(value);
                    break;
                case kLowXover:   s.late.setxover_low(value); break;
                case kLowMult:    s.late.setrt60_factor_low(value); break;
                case kHighCut:
                    s.early.setoutputlpf(value);
                    s.late.setoutputlpf(value);
                    break;
                case kHighXover:  s.late.setxover_high(value); break;
                case kHighMult:   s.late.setrt60_factor_high(value); break;
                case kSpin:       s.late.setspin(value); break;
                case kWander:     s.late.setwander(value); break;
                case kDecay:      s.late.setrt60(value); break;
                case kEarlySend:  s.early_send = value / 100.0f; break;
                case kModulation: {
                    float mod = (value == 0.0f) ? 0.001f : value / 100.0f;
                    s.late.setspinfactor(mod);
                    s.late.setlfofactor(mod);
                    break;
                }
            }
        }
    }

    // Рендер блоками BUFFER_SIZE. STEREO (L и R — разные буферы).
    // В mono (R==L) — дублируем вход в оба, затем усредняем на выходе.
    const bool stereo = (R != L);
    float inL[BUFFER_SIZE], inR[BUFFER_SIZE];
    for (uint32_t off = 0; off < n; off += BUFFER_SIZE) {
        uint32_t bf = (n - off < BUFFER_SIZE) ? (n - off) : BUFFER_SIZE;
        for (uint32_t i = 0; i < bf; ++i) {
            inL[i] = L[off + i];
            inR[i] = stereo ? R[off + i] : L[off + i];
        }
        // processreplace принимает НЕ const вход (пишет в него? нет — но сигнатура
        // такая). Передаём рабочие буферы.
        s.early.processreplace(inL, inR, s.earlyOut[0], s.earlyOut[1], static_cast<long>(bf));
        for (uint32_t i = 0; i < bf; ++i) {
            s.lateIn[0][i] = s.early_send * s.earlyOut[0][i] + inL[i];
            s.lateIn[1][i] = s.early_send * s.earlyOut[1][i] + inR[i];
        }
        s.late.processreplace(s.lateIn[0], s.lateIn[1], s.lateOut[0], s.lateOut[1], bf);
        for (uint32_t i = 0; i < bf; ++i) {
            float outL = s.dryLevel * inL[i];
            float outR = s.dryLevel * inR[i];
            if (s.earlyLevel > 0.0f) { outL += s.earlyLevel * s.earlyOut[0][i]; outR += s.earlyLevel * s.earlyOut[1][i]; }
            if (s.lateLevel  > 0.0f) { outL += s.lateLevel  * s.lateOut[0][i];  outR += s.lateLevel  * s.lateOut[1][i]; }
            L[off + i] = outL;
            if (stereo) R[off + i] = outR;
        }
    }
}

void processMono(void* st, float* buf, PFrames frames, const ScParams& sc) {
    process(st, buf, buf, frames, sc);
}

int latency(const void*) { return 0; }
float meter(const void*, int) { return 0.f; }

const ParamDesc kParams[kNumParams] = {
    { "dry",         0.f,   100.f,  80.f,  0, 0, "%",  "Уровень сухого сигнала" },
    { "early",       0.f,   100.f,  10.f,  0, 0, "%",  "Уровень ранних отражений" },
    { "late",        0.f,   100.f,  20.f,  0, 0, "%",  "Уровень хвоста (late reverb)" },
    { "size",       10.f,    60.f,  24.f,  0, 0, "m",  "Размер помещения" },
    { "width",      50.f,   150.f, 100.f,  0, 0, "%",  "Стерео-ширина" },
    { "predelay",    0.f,   100.f,   4.f,  0, 1, "ms", "Пре-дилей (задержка до реверба)" },
    { "diffuse",     0.f,   100.f,  90.f,  0, 0, "%",  "Диффузия" },
    { "low_cut",     0.f,   200.f,   4.f,  0, 1, "Hz", "ФВЧ на выходе (обрез низа)" },
    { "low_xover", 200.f,  1200.f, 500.f,  0, 1, "Hz", "Частота раздела НЧ" },
    { "low_mult",    0.5f,   2.5f,  1.3f, 0, 0, "X",  "Множитель времени НЧ" },
    { "high_cut", 1000.f, 16000.f,7600.f,  0, 1, "Hz", "ФНЧ на выходе (обрез верха)" },
    { "high_xover",1000.f,16000.f,5500.f,  0, 1, "Hz", "Частота раздела ВЧ" },
    { "high_mult",   0.2f,   1.2f,  0.5f, 0, 0, "X",  "Множитель времени ВЧ" },
    { "spin",        0.f,    10.f,   3.3f, 0, 0, "Hz", "Скорость модуляции" },
    { "wander",      0.f,    40.f,  15.f,  0, 0, "ms", "Глубина модуляции (wander)" },
    { "decay",       0.1f,   10.f,   1.3f, 0, 1, "s",  "Время затухания (RT60)" },
    { "early_send",  0.f,   100.f,  20.f,  0, 0, "%",  "Посыл ранних отражений в хвост" },
    { "modulation",  0.f,   100.f,  15.f,  0, 0, "%",  "Модуляция" },
};

const KernelDesc kDesc = [] {
    KernelDesc d{};
    d.type = "dfhall";
    d.n_params = kNumParams;
    d.n_meters = 0;
    d.state_bytes = static_cast<uint32_t>(sizeof(State));
    d.params = kParams;
    d.meters = nullptr;
    d.init = &init; d.reset = &reset; d.set = &set; d.process = &process;
    d.processMono = &processMono; d.latency = &latency; d.meter = &meter; d.destroy = &destroy;
    d.n_plots = 0; d.plots = nullptr; d.plot = nullptr; d.capture = nullptr;
    return d;
}();

} // namespace

const KernelDesc* dfHallDesc() { return &kDesc; }

} // namespace mixg::dsp
