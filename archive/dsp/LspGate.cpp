// MIX.G — native-ядро LSP Gate (реализация поверх lsp-dsp-units).
#include "dsp/LspGate.h"

#ifdef MIXG_HAVE_LSP_DSP

#include <lsp-plug.in/dsp/dsp.h>
#include <lsp-plug.in/dsp-units/dynamics/Gate.h>

#include <cmath>
#include <cstring>
#include <algorithm>
#include <new>

namespace mixg::dsp {

namespace {

using namespace lspgateparam;

inline float dbLin(float db) { return std::pow(10.f, db * 0.05f); }
inline float linDb(float x) { return x > 1e-12f ? 20.f * std::log10(x) : -240.f; }

// LSP-нормализованные attack/release (0..1) → миллисекунды (как в LSP UI:
// экспоненциальная шкала 0.001..(max)). Аппроксимация, достаточная для UI.
inline float normMs(float n) {          // 0..1 → 0..1000 мс экспоненциально
    const float a = std::clamp(n, 0.f, 1.f);
    return 1.0f * std::pow(1000.0f, a);
}

struct State {
    int sr = 48000;
    ::lsp::dspu::Gate* gate = nullptr;

    // Параметры (храним в исходных единицах).
    float thrDb = -24, zoneDb = -6, hystThrDb = -12, hystZoneDb = -6;
    float reductionDb = -24;        // отрицательное значение = подавление
    float attackN = 0.7f, releaseN = 0.8f, holdN = 0.f;
    float makeupDb = 0, inDb = 0, outDb = 0;
    float dryDb = -80, wetDb = 0;
    bool  bUpdate = true;

    // Буферы усиления/огибающей (выделены в init).
    float* gain = nullptr;
    float* env  = nullptr;
    int    cap  = 0;

    // История огибающей (dB) для capture/графика в UI (ring).
    float hist[512] = {0};
    int   histPos = 0;

    float meterGr = 0, meterEnv = -120, meterOpen = 0;
};

void pushSettings(State& s);

bool init(void* st, int sr) {
    auto& s = *static_cast<State*>(st);
    new (st) State();   // инициализаторы членов без конструктора не выполняются
    s.sr = sr > 0 ? sr : 48000;
    ::lsp::dsp::init();

    s.gate = new (std::nothrow) ::lsp::dspu::Gate();
    if (!s.gate) return false;
    s.gate->construct();
    s.gate->set_sample_rate(static_cast<size_t>(s.sr));

    s.cap = 4096;
    s.gain = new (std::nothrow) float[s.cap];
    s.env  = new (std::nothrow) float[s.cap];
    if (!s.gain || !s.env) return false;
    std::memset(s.gain, 0, sizeof(float) * s.cap);
    std::memset(s.env, 0, sizeof(float) * s.cap);

    pushSettings(s);
    return true;
}

void pushSettings(State& s) {
    // ВАЖНО (защита от livelock внутри LSP Gate::process): процесс разбивает
    // поток по пересечению knee-порогов двух кривых (open-кривая 0, close-кривая 1).
    // Если e одновременно > curve0.end(=openThr) и < curve1.start(=closeThr*closeZone),
    // внутренний while не продвигает curr_i и переключает кривые туда-обратно —
    // бесконечный цикл (RT-поток вешается на 100% CPU). Инвариант, исключающий
    // перекрытие: closeThr*closeZone <= openThr (гейт закрывается НИЖЕ, чем
    // открывается). Обеспечиваем его здесь — иначе ядро опасно для лайва.
    const float thrDb     = s.thrDb;                          // open threshold
    const float openZone  = std::clamp(dbLin(s.zoneDb),     0.0001f, 1.0f);
    float       closeZone = std::clamp(dbLin(s.hystZoneDb), 0.0001f, 1.0f);
    // close threshold не должен превышать open threshold.
    float hystDb = std::min(s.hystThrDb, thrDb);
    const float openLin  = dbLin(thrDb);
    float       closeLin = dbLin(hystDb);
    // Гарантируем closeLin*closeZone <= openLin (пересечение пусто).
    // Если closeLin*closeZone > openLin — уменьшаем closeZone (сжимаем knee).
    if (closeLin * closeZone > openLin && closeLin > 0.f) {
        closeZone = std::max(0.0001f, openLin / closeLin * 0.999f);
    }

    s.gate->set_open_threshold(openLin);
    s.gate->set_close_threshold(closeLin);
    s.gate->set_open_zone(openZone);
    s.gate->set_close_zone(closeZone);
    // reduction — линейный gain <=1 (подавление)
    s.gate->set_reduction(dbLin(s.reductionDb));
    s.gate->set_timings(normMs(s.attackN), normMs(s.releaseN));
    s.gate->set_hold(normMs(s.holdN));
    s.gate->update_settings();
}

void set(void* st, const float* v, bool /*bypass*/) {
    auto& s = *static_cast<State*>(st);
    s.thrDb      = std::clamp(v[kThreshold], -60.f, 0.f);
    s.zoneDb     = std::clamp(v[kZone], -60.f, 0.f);
    s.hystThrDb  = std::clamp(v[kHystThresh], -60.f, 0.f);
    s.hystZoneDb = std::clamp(v[kHystZone], -60.f, 0.f);
    s.reductionDb= std::clamp(v[kReduction], -72.f, 0.f);   // <=0
    s.attackN    = std::clamp(v[kAttack], 0.f, 1.f);
    s.releaseN   = std::clamp(v[kRelease], 0.f, 1.f);
    s.holdN      = std::clamp(v[kHold], 0.f, 1.f);
    s.makeupDb   = std::clamp(v[kMakeup], -60.f, 60.f);
    s.inDb       = std::clamp(v[kInputGain], -80.f, 60.f);
    s.outDb      = std::clamp(v[kOutputGain], -80.f, 60.f);
    s.dryDb      = std::clamp(v[kDry], -80.f, 20.f);
    s.wetDb      = std::clamp(v[kWet], -80.f, 20.f);
    if (s.gate) pushSettings(s);
}

void destroy(void* st) {
    auto& s = *static_cast<State*>(st);
    delete[] s.gain; s.gain = nullptr;
    delete[] s.env;  s.env = nullptr;
    if (s.gate) { s.gate->destroy(); delete s.gate; s.gate = nullptr; }
}

void reset(void* st) {
    auto& s = *static_cast<State*>(st);
    if (s.gate) { s.gate->destroy(); s.gate->construct(); s.gate->set_sample_rate(s.sr); pushSettings(s); }
}

void process(void* st, float* L, float* R, PFrames frames, const ScParams& sc) {
    auto& s = *static_cast<State*>(st);
    if (!s.gate) return;
    const int n = static_cast<int>(frames);
    if (n > s.cap) return;

    const float inGain  = dbLin(s.inDb);
    const float won     = dbLin(s.wetDb);
    const float dg      = dbLin(s.dryDb);
    const float mk      = dbLin(s.makeupDb + s.outDb);

    // Сайдчейн: моно-сумма или внешний ключ.
    for (int i = 0; i < n; ++i) {
        const float m = (sc.active && sc.buffer ? sc.buffer[i] * sc.keyGain : (L[i] + R[i]) * 0.5f) * inGain;
        s.env[i] = m;
    }
    // LSP Gate: gain на каждый сэмпл по ключу, плюс огибающая (env).
    s.gate->process(s.gain, s.env, s.env, n);

    float minG = 1.f, maxEnv = 0.f;
    bool anyOpen = false;
    for (int i = 0; i < n; ++i) {
        const float g = s.gain[i];
        if (g < minG) minG = g;
        if (s.env[i] > maxEnv) maxEnv = s.env[i];
        if (g > 0.9f) anyOpen = true;          // >-0.9 dB — гейт открыт
        const float wet = g * mk;
        const float lIn = L[i] * inGain, rIn = R[i] * inGain;   // читаем ДО записи
        L[i] = lIn * dg + lIn * wet * won;
        if (R != L) R[i] = rIn * dg + rIn * wet * won;          // mono: без дубля
    }
    s.meterGr   = linDb(std::max(minG, 1e-6f));
    s.meterEnv  = linDb(std::max(maxEnv, 1e-6f));   // dB огибающей входа
    s.meterOpen = anyOpen ? 1.f : 0.f;
    // Записываем пик огибающей блока в ring-историю (для capture в UI).
    s.hist[s.histPos] = s.meterEnv;
    s.histPos = (s.histPos + 1) & 511;
}

int latency(const void*) { return 0; }

float meter(const void* st, int idx) {
    const auto& s = *static_cast<const State*>(st);
    switch (idx) {
        case kMeterGr:  return s.meterGr;
        case kMeterEnv: return s.meterEnv;
        case kMeterOpen: return s.meterOpen;
        default: return 0.f;
    }
}

// График 0 — кривая переноса гейта (вход dB → выход dB).
// Используем РЕАЛЬНУЮ кривую Gate::curve() (как LSP UI): curve(inLin)
// возвращает выходной уровень (линейно). Строим по лог-сетке -60..0 dB.
bool plot(const void* st, int idx, float* out, int count) {
    auto& s = *const_cast<State*>(static_cast<const State*>(st));
    if (!s.gate || idx != 0 || count <= 0) return false;
    for (int i = 0; i < count; ++i) {
        const float inDb = -60.f + 60.f * (static_cast<float>(i) / (count - 1));
        const float inLin = std::pow(10.f, inDb * 0.05f);
        const float c = s.gate->curve(inLin, false);   // выход (линейно)
        out[i] = linDb(std::max(c, 1e-6f));
    }
    return true;
}

// Снимок истории огибающей (dB) — для живого графика входа гейта.
int capture(const void* st, float* out, int max) {
    const auto& s = *static_cast<const State*>(st);
    const int n = std::min(max, 512);
    for (int i = 0; i < n; ++i) out[i] = s.hist[(s.histPos + i) & 511];
    return n;
}

void processMono(void* st, float* buf, PFrames frames, const ScParams& sc) {
    process(st, buf, buf, frames, sc);
}

const ParamDesc kParams[kNumParams] = {
    { "threshold",  -60.f, 0.f, -24.f, 0, 0, "dB", "Порог открытия гейта: выше — пропускает" },
    { "zone",       -60.f, 0.f, -6.f,  0, 0, "dB", "Ширина зоны плавного перехода на открытии" },
    { "hyst_threshold", -60.f, 0.f, -12.f, 0, 0, "dB", "Порог закрытия (гистерезис), ниже порога открытия" },
    { "hyst_zone",  -60.f, 0.f, -6.f,  0, 0, "dB", "Ширина зоны перехода на закрытии" },
    { "reduction",  -72.f, 0.f, -24.f, 0, 0, "dB", "Насколько сильно глушится закрытый сигнал" },
    { "attack",     0.f, 1.f, 0.7f, 0, 0, "", "Скорость открытия (0 — медленно, 1 — быстро)" },
    { "release",    0.f, 1.f, 0.8f, 0, 0, "", "Скорость закрытия (0 — медленно, 1 — быстро)" },
    { "hold",       0.f, 1.f, 0.f,  0, 0, "", "Удержание открытого состояния" },
    { "makeup",     -60.f, 60.f, 0.f, 0, 0, "dB", "Компенсация громкости" },
    { "input_gain", -80.f, 60.f, 0.f, 0, 0, "dB", "Входной гейн" },
    { "output_gain",-80.f, 60.f, 0.f, 0, 0, "dB", "Выходной гейн" },
    { "sc_mode",    0.f, 1.f, 0.33f, 1, 0, "", "Режим сайдчейна (детектора)" },
    { "sc_preamp",  -80.f, 40.f, 0.f, 0, 0, "dB", "Усиление ключа сайдчейна" },
    { "sc_reactivity", 0.f, 1.f, 0.78f, 0, 0, "", "Скорость реакции детектора" },
    { "sc_lookahead", 0.f, 1.f, 0.f,  0, 0, "", "Упреждение детектора (latency)" },
    { "lp_mode",    0.f, 1.f, 0.f, 1, 0, "", "Фильтр НЧ в ключе (вкл/выкл)" },
    { "lp_freq",    0.f, 1.f, 1.f, 0, 0, "", "Частота фильтра НЧ ключа" },
    { "hp_mode",    0.f, 1.f, 0.f, 1, 0, "", "Фильтр ВЧ в ключе (вкл/выкл)" },
    { "hp_freq",    0.f, 1.f, 0.f, 0, 0, "", "Частота фильтра ВЧ ключа" },
    { "dry",        -80.f, 20.f, -80.f, 0, 0, "dB", "Уровень сухого сигнала" },
    { "wet",        -80.f, 20.f, 0.f, 0, 0, "dB", "Уровень обработанного сигнала" },
};

const MeterDesc kMeters[3] = {
    { "gain_reduction", "dB" },
    { "envelope", "dB" },
    { "open", "" },
};
const PlotDesc kPlots[1] = { { "Transfer", 1 /*transfer*/, -60.f, 0.f, 256 } };

const KernelDesc kDesc = {
    "lspgate",
    kNumParams,
    3,
    static_cast<uint32_t>(sizeof(State)),
    kParams,
    kMeters,
    &init, &reset, &set, &process, &processMono, &latency, &meter, &destroy,
    1, kPlots, &plot, &capture,
};

} // namespace

const KernelDesc* lspGateDesc() { return &kDesc; }

} // namespace mixg::dsp

#else  // !MIXG_HAVE_LSP_DSP

namespace mixg::dsp {
const KernelDesc* lspGateDesc() { return nullptr; }
} // namespace mixg::dsp

#endif // MIXG_HAVE_LSP_DSP
