// MIX.G — native-ядро LSP Compressor (реализация поверх lsp-dsp-units).
#include "dsp/LspComp.h"

#ifdef MIXG_HAVE_LSP_DSP

#include <lsp-plug.in/dsp/dsp.h>
#include <lsp-plug.in/dsp-units/dynamics/Compressor.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>

namespace mixg::dsp {
namespace {

using namespace lspcompparam;

inline float dbLin(float db) { return std::pow(10.f, db * 0.05f); }
inline float linDb(float x) { return x > 1e-12f ? 20.f * std::log10(x) : -240.f; }

struct State {
    int sr = 48000;
    ::lsp::dspu::Compressor* comp = nullptr;

    float atkThrDb = -12, relThrDb = -80, atkMs = 20, relMs = 100, holdMs = 0;
    float ratio = 4, kneeDb = -6, makeupDb = 0, boostThrDb = -72, boostAmtDb = 6;
    int   mode = 0;
    float inDb = 0, outDb = 0, dryDb = -80, wetDb = 0;

    float* gain = nullptr;
    float* env  = nullptr;
    int    cap  = 0;
    float meterGr = 0, meterEnv = -120;

    // История GR (для capture/огибающей в UI).
    float hist[512] = {0};
    int   histPos = 0;
    float curveIn[512] = {0};
    float curveOut[512] = {0};
};

void pushSettings(State& s) {
    s.comp->set_attack_threshold(dbLin(s.atkThrDb));
    s.comp->set_release_threshold(dbLin(s.relThrDb));
    s.comp->set_timings(s.atkMs, s.relMs);
    s.comp->set_hold(s.holdMs);
    s.comp->set_ratio(std::max(1.f, s.ratio));
    s.comp->set_knee(dbLin(s.kneeDb));
    s.comp->set_boost_threshold(dbLin(s.boostThrDb));
    s.comp->set_mode(static_cast<size_t>(std::clamp(s.mode, 0, 2)));
    s.comp->update_settings();
}

bool init(void* st, int sr) {
    auto& s = *static_cast<State*>(st);
    new (st) State();   // инициализаторы членов (hist, дефолты) без конструктора не работают
    s.sr = sr > 0 ? sr : 48000;
    ::lsp::dsp::init();
    s.comp = new (std::nothrow) ::lsp::dspu::Compressor();
    if (!s.comp) return false;
    s.comp->construct();
    s.comp->set_sample_rate(static_cast<size_t>(s.sr));
    s.cap = 4096;
    s.gain = new (std::nothrow) float[s.cap];
    s.env  = new (std::nothrow) float[s.cap];
    if (!s.gain || !s.env) return false;
    std::memset(s.gain, 0, sizeof(float)*s.cap);
    std::memset(s.env, 0, sizeof(float)*s.cap);
    pushSettings(s);
    return true;
}

void set(void* st, const float* v, bool) {
    auto& s = *static_cast<State*>(st);
    s.atkThrDb  = std::clamp(v[kAttackThr], -60.f, 0.f);
    s.relThrDb  = std::clamp(v[kReleaseThr], -80.f, 0.f);
    s.atkMs     = std::clamp(v[kAttackMs], 0.f, 2000.f);
    s.relMs     = std::clamp(v[kReleaseMs], 0.f, 5000.f);
    s.holdMs    = std::clamp(v[kHoldMs], 0.f, 1000.f);
    s.ratio     = std::clamp(v[kRatio], 1.f, 100.f);
    s.kneeDb    = std::clamp(v[kKneeDb], -24.f, 0.f);
    s.makeupDb  = std::clamp(v[kMakeupDb], -60.f, 60.f);
    s.boostThrDb= std::clamp(v[kBoostThr], -120.f, -60.f);
    s.boostAmtDb= std::clamp(v[kBoostAmt], -72.f, 72.f);
    s.mode      = static_cast<int>(std::clamp(v[kMode], 0.f, 2.f) + 0.5f);
    s.inDb      = std::clamp(v[kInputGain], -80.f, 60.f);
    s.outDb     = std::clamp(v[kOutputGain], -80.f, 60.f);
    s.dryDb     = std::clamp(v[kDry], -80.f, 20.f);
    s.wetDb     = std::clamp(v[kWet], -80.f, 20.f);
    if (s.comp) pushSettings(s);
}

void destroy(void* st) {
    auto& s = *static_cast<State*>(st);
    delete[] s.gain; s.gain = nullptr;
    delete[] s.env;  s.env = nullptr;
    if (s.comp) { s.comp->destroy(); delete s.comp; s.comp = nullptr; }
}

void reset(void* st) {
    auto& s = *static_cast<State*>(st);
    if (s.comp) { s.comp->destroy(); s.comp->construct(); s.comp->set_sample_rate(s.sr); pushSettings(s); }
}

void process(void* st, float* L, float* R, PFrames frames, const ScParams& sc) {
    auto& s = *static_cast<State*>(st);
    if (!s.comp) return;
    const int n = static_cast<int>(frames);
    if (n > s.cap) return;

    const float inGain = dbLin(s.inDb);
    const float wet = dbLin(s.wetDb);
    const float dry = dbLin(s.dryDb);
    const float mk  = dbLin(s.makeupDb + s.outDb);

    for (int i = 0; i < n; ++i) {
        const float m = (sc.active && sc.buffer ? sc.buffer[i] * sc.keyGain : (L[i] + R[i]) * 0.5f) * inGain;
        s.env[i] = m;
    }
    s.comp->process(s.gain, s.env, s.env, n);

    float minG = 1.f;
    for (int i = 0; i < n; ++i) {
        const float g = s.gain[i];
        if (g < minG) minG = g;
        const float w = g * mk;
        const float lIn = L[i] * inGain, rIn = R[i] * inGain;   // читаем ДО записи
        L[i] = lIn * dry + lIn * w * wet;
        if (R != L) R[i] = rIn * dry + rIn * w * wet;           // mono: R==L, не дублируем
    }
    s.meterGr = linDb(std::max(minG, 1e-6f));
    // История GR для UI-графика.
    s.hist[s.histPos] = s.meterGr;
    s.histPos = (s.histPos + 1) & 511;
}

// График 0 — кривая переноса (transfer): вход dB -> выход dB.
bool plot(const void* st, int idx, float* out, int count) {
    auto& s = *const_cast<State*>(static_cast<const State*>(st));
    if (!s.comp || idx != 0 || count <= 0) return false;
    // Входные точки: -60..0 dB (равномерно по дБ).
    for (int i = 0; i < count; ++i) {
        const float inDb = -60.f + 60.f * (static_cast<float>(i) / (count - 1));
        const float inLin = std::pow(10.f, inDb * 0.05f);
        const float g = s.comp->curve(inLin);          // линейный gain на этой точке
        out[i] = inDb + linDb(std::max(g, 1e-6f));     // выход dB
    }
    return true;
}

// Снимок истории GR (для огибающей/волны в UI).
int capture(const void* st, float* out, int max) {
    const auto& s = *static_cast<const State*>(st);
    const int n = std::min(max, 512);
    for (int i = 0; i < n; ++i) {
        const int idx = (s.histPos + i) & 511;
        out[i] = s.hist[idx];
    }
    return n;
}

int latency(const void*) { return 0; }
float meter(const void* st, int idx) {
    const auto& s = *static_cast<const State*>(st);
    return idx == kMeterGr ? s.meterGr : (idx == kMeterEnv ? s.meterEnv : 0.f);
}
void processMono(void* st, float* buf, PFrames frames, const ScParams& sc) { process(st, buf, buf, frames, sc); }

const ParamDesc kParams[kNumParams] = {
    { "attack_threshold", -60.f, 0.f, -12.f, 0, 0, "dB", "Порог срабатывания (атака): выше него — компрессия" },
    { "release_threshold", -80.f, 0.f, -80.f, 0, 0, "dB", "Порог отпускания: ниже него компрессия снимается" },
    { "attack_time", 0.f, 2000.f, 20.f, 0, 1, "ms", "Время атаки: как быстро срабатывает компрессия" },
    { "release_time", 0.f, 5000.f, 100.f, 0, 1, "ms", "Время восстановления: как быстро гейн возвращается" },
    { "hold_time", 0.f, 1000.f, 0.f, 0, 1, "ms", "Удержание состояния после спада сигнала" },
    { "ratio", 1.f, 100.f, 4.f, 0, 1, ":1", "Степень сжатия: во сколько раз давится превышение порога" },
    { "knee", -24.f, 0.f, -6.f, 0, 0, "dB", "Мягкость колена у порога (0 — жёсткий излом)" },
    { "makeup", -60.f, 60.f, 0.f, 0, 0, "dB", "Восстановление громкости после компрессии" },
    { "boost_threshold", -120.f, -60.f, -72.f, 0, 0, "dB", "Порог буста слабых сигналов" },
    { "boost_amount", -72.f, 72.f, 6.f, 0, 0, "dB", "Величина буста слабых сигналов" },
    { "mode", 0.f, 2.f, 0.f, 1, 0, "", "Алгоритм: 0 down, 1 up, 2 booster" },
    { "input_gain", -80.f, 60.f, 0.f, 0, 0, "dB", "Входной гейн (до детектора)" },
    { "output_gain", -80.f, 60.f, 0.f, 0, 0, "dB", "Выходной гейн (после обработки)" },
    { "dry", -80.f, 20.f, -80.f, 0, 0, "dB", "Уровень сухого (необработанного) сигнала" },
    { "wet", -80.f, 20.f, 0.f, 0, 0, "dB", "Уровень обработанного сигнала" },
};
const MeterDesc kMeters[2] = { { "gain_reduction", "dB" }, { "envelope", "dB" } };
const PlotDesc kPlots[1] = { { "Transfer", 1 /*transfer*/, -60.f, 0.f, 256 } };
const KernelDesc kDesc = {
    "lspcomp", kNumParams, 2, static_cast<uint32_t>(sizeof(State)),
    kParams, kMeters, &init, &reset, &set, &process, &processMono, &latency, &meter, &destroy,
    1, kPlots, &plot, &capture,
};

} // namespace
const KernelDesc* lspCompDesc() { return &kDesc; }
} // namespace mixg::dsp

#else
namespace mixg::dsp { const KernelDesc* lspCompDesc() { return nullptr; } }
#endif
