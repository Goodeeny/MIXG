// MIX.G — native-ядро LSP Limiter (реализация поверх lsp-dsp-units).
#include "dsp/LspLimiter.h"

#ifdef MIXG_HAVE_LSP_DSP

#include <lsp-plug.in/dsp/dsp.h>
#include <lsp-plug.in/dsp-units/dynamics/Limiter.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>

namespace mixg::dsp {
namespace {

using namespace lsplimparam;

inline float dbLin(float db) { return std::pow(10.f, db * 0.05f); }
inline float linDb(float x) { return x > 1e-12f ? 20.f * std::log10(x) : -240.f; }

// Кольцо задержки для выравнивания с lookahead.
struct Ring {
    float* buf = nullptr; int cap = 0, write = 0;
    bool alloc(int n) { buf = new (std::nothrow) float[n]; if (!buf) return false;
        std::memset(buf, 0, sizeof(float)*n); cap = n; write = 0; return true; }
    void release() { delete[] buf; buf = nullptr; cap = 0; }
    void clear() { if (buf) std::memset(buf, 0, sizeof(float)*cap); write = 0; }
    inline float read(int d) const { int r = write - d; while (r < 0) r += cap; return buf[r]; }
    inline void push(float x) { buf[write] = x; if (++write >= cap) write = 0; }
};

struct State {
    int sr = 48000;
    ::lsp::dspu::Limiter* lim = nullptr;

    float thrDb = 0, kneeDb = 0, atkMs = 1, relMs = 100, lookMs = 0;
    bool  alr = true; float alrAtkMs = 20, alrRelMs = 100;
    float inDb = 0, outDb = 0;

    float* gain = nullptr;
    float* sc   = nullptr;
    int    cap  = 0;
    Ring dL, dR;
    int lookSamples = 0;
    float meterGr = 0;
    // История GR для UI-огибающей.
    float hist[512] = {0};
    int   histPos = 0;
};

void pushSettings(State& s) {
    s.lim->set_threshold(dbLin(s.thrDb), true);
    s.lim->set_knee(dbLin(s.kneeDb));    // LSP knee — линейный gain (GAIN_AMP)
    s.lim->set_attack(s.atkMs);
    s.lim->set_release(s.relMs);
    s.lim->set_lookahead(s.lookMs);
    s.lim->set_alr(s.alr);
    if (s.alr) { s.lim->set_alr_attack(s.alrAtkMs); s.lim->set_alr_release(s.alrRelMs); }
    s.lim->update_settings();
    s.lookSamples = static_cast<int>(s.lookMs * 0.001f * s.sr + 0.5f);
}

bool init(void* st, int sr) {
    auto& s = *static_cast<State*>(st);
    new (st) State();   // инициализаторы членов (hist, дефолты) без конструктора не работают
    s.sr = sr > 0 ? sr : 48000;
    ::lsp::dsp::init();
    s.lim = new (std::nothrow) ::lsp::dspu::Limiter();
    if (!s.lim) return false;
    s.lim->construct();
    s.lim->init(static_cast<size_t>(s.sr), 20.0f);   // max_sr, max lookahead (ms)
    s.lim->set_sample_rate(static_cast<size_t>(s.sr));
    s.lim->set_mode(::lsp::dspu::LM_HERM_THIN);
    s.cap = 4096;
    s.gain = new (std::nothrow) float[s.cap];
    s.sc   = new (std::nothrow) float[s.cap];
    if (!s.gain || !s.sc) return false;
    std::memset(s.gain, 0, sizeof(float)*s.cap);
    std::memset(s.sc, 0, sizeof(float)*s.cap);
    const int ringCap = static_cast<int>(0.050f * s.sr) + 8;   // под lookahead до 20 мс+
    if (!s.dL.alloc(ringCap) || !s.dR.alloc(ringCap)) return false;
    pushSettings(s);
    return true;
}

void set(void* st, const float* v, bool) {
    auto& s = *static_cast<State*>(st);
    s.thrDb   = std::clamp(v[kThreshold], -48.f, 0.f);
    s.kneeDb  = std::clamp(v[kKneeDb], -12.f, 12.f);
    s.atkMs   = std::clamp(v[kAttackMs], 0.f, 1000.f);
    s.relMs   = std::clamp(v[kReleaseMs], 0.f, 5000.f);
    s.lookMs  = std::clamp(v[kLookaheadMs], 0.f, 20.f);
    s.alr     = v[kAlr] >= 0.5f;
    s.alrAtkMs= std::clamp(v[kAlrAttackMs], 0.f, 1000.f);
    s.alrRelMs= std::clamp(v[kAlrReleaseMs], 0.f, 5000.f);
    s.inDb    = std::clamp(v[kInputGain], -80.f, 60.f);
    s.outDb   = std::clamp(v[kOutputGain], -80.f, 60.f);
    if (s.lim) pushSettings(s);
}

void destroy(void* st) {
    auto& s = *static_cast<State*>(st);
    delete[] s.gain; s.gain = nullptr;
    delete[] s.sc;   s.sc = nullptr;
    s.dL.release(); s.dR.release();
    if (s.lim) { s.lim->destroy(); delete s.lim; s.lim = nullptr; }
}

void reset(void* st) {
    auto& s = *static_cast<State*>(st);
    if (s.lim) { s.lim->destroy(); s.lim->construct(); s.lim->init((size_t)s.sr, 20.0f);
        s.lim->set_sample_rate((size_t)s.sr); s.lim->set_mode(::lsp::dspu::LM_HERM_THIN); pushSettings(s); }
    s.dL.clear(); s.dR.clear();
}

void process(void* st, float* L, float* R, PFrames frames, const ScParams& scp) {
    auto& s = *static_cast<State*>(st);
    if (!s.lim) return;
    const int n = static_cast<int>(frames);
    if (n > s.cap) return;

    const float inGain = dbLin(s.inDb);
    const float outGain = dbLin(s.outDb);
    const int look = std::min(s.lookSamples, s.dL.cap - 1);

    // Детектор: моно-сумма (или sidechain) с входным gain.
    for (int i = 0; i < n; ++i) {
        const float m = (scp.active && scp.buffer ? scp.buffer[i] * scp.keyGain : (L[i] + R[i]) * 0.5f) * inGain;
        s.sc[i] = m;
    }
    s.lim->process(s.gain, s.sc, n);

    float minG = 1.f;
    for (int i = 0; i < n; ++i) {
        const float g = s.gain[i];
        if (g < minG) minG = g;
        // Читаем оба канала ДО записи; mono (R==L) — один буфер.
        float l = L[i] * inGain;
        float r = l;
        const bool stereo = (R != L);
        if (stereo) r = R[i] * inGain;
        // Задерживаем аудио на lookahead.
        if (look > 0) {
            const float dl = s.dL.read(look);
            s.dL.push(l);
            l = dl;
            if (stereo) { const float dr = s.dR.read(look); s.dR.push(r); r = dr; }
        }
        L[i] = l * g * outGain;
        if (stereo) R[i] = r * g * outGain;
    }
    s.meterGr = linDb(std::max(minG, 1e-6f));
    s.hist[s.histPos] = s.meterGr;
    s.histPos = (s.histPos + 1) & 511;
}

int latency(const void* st) { return static_cast<const State*>(st)->lookSamples; }

float meter(const void* st, int idx) {
    const auto& s = *static_cast<const State*>(st);
    return idx == kMeterGr ? s.meterGr : 0.f;
}

// График 0 — кривая переноса лимитера (вход dB → выход dB): прозрачно до
// порога, выше — в потолок; knee сглаживает стык (мягкое колено).
bool plot(const void* st, int idx, float* out, int count) {
    const auto& s = *static_cast<const State*>(st);
    if (idx != 0 || count <= 0) return false;
    const float thr = s.thrDb;
    const float kn  = std::max(0.01f, s.kneeDb);            // ширина колена, дБ
    const float lo  = thr - kn * 0.5f, hi = thr + kn * 0.5f;
    for (int i = 0; i < count; ++i) {
        const float inDb = -60.f + 60.f * (static_cast<float>(i) / (count - 1));
        float outDb;
        if (inDb <= lo)      outDb = inDb;
        else if (inDb >= hi) outDb = thr;
        else {
            const float t = (inDb - lo) / kn;   // 0..1 в колене
            const float x = inDb - thr;          // избыток над порогом
            outDb = inDb - x * t * t;            // плавное подавление до thr
            outDb = std::min(outDb, thr);
        }
        out[i] = outDb;
    }
    return true;
}

// Снимок истории GR.
int capture(const void* st, float* out, int max) {
    const auto& s = *static_cast<const State*>(st);
    const int n = std::min(max, 512);
    for (int i = 0; i < n; ++i) out[i] = s.hist[(s.histPos + i) & 511];
    return n;
}

void processMono(void* st, float* buf, PFrames frames, const ScParams& sc) { process(st, buf, buf, frames, sc); }

const ParamDesc kParams[kNumParams] = {
    { "threshold", -48.f, 0.f, 0.f, 0, 0, "dB", "Потолок (ceiling): выше него уровень не выходит" },
    { "knee", -12.f, 12.f, 0.f, 0, 0, "dB", "Мягкость колена у потолка" },
    { "attack", 0.f, 1000.f, 1.f, 0, 1, "ms", "Время атаки лимитера (обычно очень мало)" },
    { "release", 0.f, 5000.f, 100.f, 0, 1, "ms", "Время восстановления после пика" },
    { "lookahead", 0.f, 20.f, 0.f, 0, 1, "ms", "Упреждение: смотреть вперёд и приглушать до пика" },
    { "alr", 0.f, 1.f, 1.f, 1, 0, "", "Авто-release (авто-время восстановления)" },
    { "alr_attack", 0.f, 1000.f, 20.f, 0, 1, "ms", "Атака авто-release" },
    { "alr_release", 0.f, 5000.f, 100.f, 0, 1, "ms", "Восстановление авто-release" },
    { "input_gain", -80.f, 60.f, 0.f, 0, 0, "dB", "Входной гейн" },
    { "output_gain", -80.f, 60.f, 0.f, 0, 0, "dB", "Выходной гейн" },
};
const MeterDesc kMeters[1] = { { "gain_reduction", "dB" } };
const PlotDesc kPlots[1] = { { "Transfer", 1 /*transfer*/, -60.f, 0.f, 256 } };
const KernelDesc kDesc = {
    "lsplimiter", kNumParams, 1, static_cast<uint32_t>(sizeof(State)),
    kParams, kMeters, &init, &reset, &set, &process, &processMono, &latency, &meter, &destroy,
    1, kPlots, &plot, &capture,
};

} // namespace
const KernelDesc* lspLimiterDesc() { return &kDesc; }
} // namespace mixg::dsp

#else
namespace mixg::dsp { const KernelDesc* lspLimiterDesc() { return nullptr; } }
#endif
