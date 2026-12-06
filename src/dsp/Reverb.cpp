#include "dsp/Reverb.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>

namespace mixg::dsp {
namespace {

using namespace rvparam;

constexpr int kNumCombs = 6;
constexpr float kPi = 3.14159265358979f;

// Времена линий задержки (в сэмплах при 44.1 кГц, как у Calf) для 4 типов
// характера. Простые/несоизмеримые числа, чтобы отражения не складывались в
// «флаттер».
struct TypeTimes {
    int tl[kNumCombs];
    int tr[kNumCombs];
};
const TypeTimes kTypes[4] = {
    // room
    { {397, 457, 549, 649, 773, 877}, {383, 429, 631, 756, 803, 901} },
    // hall
    { {697, 957, 649, 1049, 473, 587}, {783, 929, 531, 1177, 501, 681} },
    // plate
    { {697, 957, 649, 1249, 1573, 1877}, {783, 929, 531, 1377, 1671, 1781} },
    // small
    { {197, 357, 549, 949, 1173, 1477}, {133, 229, 431, 1277, 1671, 1881} },
};

// Линия задержки фиксированной ёмкости (аллоцируется в init).
// activeSamples — текущая длина чтения (управляется refreshTables).
struct Line {
    float* buf    = nullptr;
    int    cap    = 0;      // ёмкость кольца
    int    active = 0;      // активная длина чтения (<= cap)
    int    write  = 0;

    bool alloc(int n) {
        buf = new (std::nothrow) float[static_cast<size_t>(n)];
        if (!buf) return false;
        std::memset(buf, 0, sizeof(float) * static_cast<size_t>(n));
        cap = n; active = n; write = 0;
        return true;
    }
    void release() { delete[] buf; buf = nullptr; cap = active = 0; }

    // Чтение на d сэмплов назад с интерполяцией (для модуляции).
    inline float readF(float d) const noexcept {
        int di = static_cast<int>(d);
        const float frac = d - static_cast<float>(di);
        int r0 = write - di;      while (r0 < 0) r0 += cap;
        int r1 = r0 - 1;          if (r1 < 0) r1 += cap;
        return buf[r0] + (buf[r1] - buf[r0]) * frac;
    }
};

struct State {
    int sampleRate = 48000;

    Line apL[kNumCombs];
    Line apR[kNumCombs];
    Line preL, preR;
    int  preSamples = 0;

    float lpL = 0.f, lpR = 0.f;
    float dampL[kNumCombs] = {0};    // демпфер на КАЖДОЕ звено (не общий lpL)
    float dampR[kNumCombs] = {0};      // демпфирующие one-pole
    float lfoPhase = 0.f, lfoInc = 0.f;
    float oldL = 0.f, oldR = 0.f;    // перекрёстная связь

    float fbL[kNumCombs] = {0};      // per-звено объединяющее затухание
    float fbR[kNumCombs] = {0};
    float loopFb = 0.5f;             // глобальная петля (кросс-связь) из decay
    float dampCoef = 0.5f;

    float size = 0.5f, decay = 2.f, damping = 0.5f;
    float predelayMs = 0.f, width = 1.f, mix = 0.3f;
    int   type = 1;

    float cSize = -1.f, cDecay = -1.f, cDamping = -1.f, cType = -1.f;
    float meterWet = -120.f;
};

inline int c_int(float f) { return static_cast<int>(f + 0.5f); }

// Суммарная длина линий (грубая оценка аккустического пути в сэмплах).
inline int actTrace(const State& s) {
    int sum = 0;
    for (int i = 0; i < kNumCombs; ++i) sum += s.apL[i].active;
    return sum;
}

// Длины линий и коэффициенты затухания. Вызывается из set и из process
// (идемпотентно по кэшу — пересчёт только при смене параметров).
inline void refreshTables(State& s) {
    if (s.size != s.cSize || s.decay != s.cDecay || s.type != c_int(s.cType)) {
        s.cSize = s.size; s.cDecay = s.decay; s.cType = static_cast<float>(s.type);

        const float srScale   = static_cast<float>(s.sampleRate) / 44100.0f;
        const float sizeScale = 0.6f + s.size * 1.0f;      // 0.6..1.6×
        const TypeTimes& t = kTypes[std::clamp(s.type, 0, 3)];

        // Покоэффициентное затухание звеньев (как в Calf): базовая «вязкость»,
        // зависящая от длины звена. НЕ учитывает время реверберации — его
        // задаёт глобальная петля (fb) ниже. Так контур устойчив: произведение
        // шести звеньев даёт сильное сжатие, а глобальный fb возвращает длину.
        const float fDec = 1000.f + 2400.f * s.size;
        for (int i = 0; i < kNumCombs; ++i) {
            const int actL = std::clamp(static_cast<int>(
                static_cast<float>(t.tl[i]) * srScale * sizeScale), 8, s.apL[i].cap - 2);
            const int actR = std::clamp(static_cast<int>(
                static_cast<float>(t.tr[i]) * srScale * sizeScale), 8, s.apR[i].cap - 2);
            s.apL[i].active = actL;
            s.apR[i].active = actR;
            s.fbL[i] = std::exp(-static_cast<float>(actL) / fDec);
            s.fbR[i] = std::exp(-static_cast<float>(actR) / fDec);
        }
        // Глобальный feedback петли из времени затухания: за decay секунд
        // амплитуда падает до −60 дБ (ln 0.001) один раз за полный проход
        // (≈ сумма длин). Держим < 0.98 для устойчивости, доли пер-звено
        // сжимают обратно на произведении их fb.
        const float loopSamples = static_cast<float>(actTrace(s));
        s.loopFb = std::min(0.985f, std::exp(
            -6.90775527898214f * loopSamples / (s.decay * static_cast<float>(s.sampleRate))));
    }
    if (s.damping != s.cDamping) {
        s.cDamping = s.damping;
        s.dampCoef = std::clamp(s.damping, 0.f, 0.98f);
    }
}

bool init(void* st, int sr) {
    auto& s = *static_cast<State*>(st);
    s.sampleRate = sr > 0 ? sr : 48000;

    const float maxScale = 1.6f * static_cast<float>(s.sampleRate) / 44100.0f;
    int maxLen = 0;
    for (const auto& t : kTypes)
        for (int i = 0; i < kNumCombs; ++i)
            maxLen = std::max(maxLen, std::max(t.tl[i], t.tr[i]));

    const int cap = static_cast<int>(static_cast<float>(maxLen) * maxScale) + 128;
    for (int i = 0; i < kNumCombs; ++i) {
        if (!s.apL[i].alloc(cap)) return false;
        if (!s.apR[i].alloc(cap)) return false;
    }
    const int preCap = static_cast<int>(0.200f * static_cast<float>(s.sampleRate)) + 2;
    if (!s.preL.alloc(preCap)) return false;
    if (!s.preR.alloc(preCap)) return false;

    s.lfoPhase = 0.f;
    s.lfoInc   = 2.f * kPi * 0.5f / static_cast<float>(s.sampleRate);  // 0.5 Гц
    s.lpL = s.lpR = 0.f;
    s.oldL = s.oldR = 0.f;
    s.cSize = s.cDecay = s.cDamping = -1.f; s.cType = -1.f;
    refreshTables(s);
    return true;
}

void destroy(void* st) {
    auto& s = *static_cast<State*>(st);
    for (int i = 0; i < kNumCombs; ++i) { s.apL[i].release(); s.apR[i].release(); }
    s.preL.release(); s.preR.release();
}

void reset(void* st) {
    auto& s = *static_cast<State*>(st);
    for (int i = 0; i < kNumCombs; ++i) {
        if (s.apL[i].buf) std::memset(s.apL[i].buf, 0, sizeof(float) * s.apL[i].cap);
        if (s.apR[i].buf) std::memset(s.apR[i].buf, 0, sizeof(float) * s.apR[i].cap);
        s.apL[i].write = 0; s.apR[i].write = 0;
    }
    if (s.preL.buf) std::memset(s.preL.buf, 0, sizeof(float) * s.preL.cap);
    if (s.preR.buf) std::memset(s.preR.buf, 0, sizeof(float) * s.preR.cap);
    s.preL.write = s.preR.write = 0;
    s.lpL = s.lpR = 0.f; s.oldL = s.oldR = 0.f; s.lfoPhase = 0.f;
}

void set(void* st, const float* v, bool /*bypass*/) {
    auto& s = *static_cast<State*>(st);
    s.size       = std::clamp(v[kSize], 0.f, 1.f);
    s.decay      = std::clamp(v[kDecay], 0.2f, 20.f);
    s.damping    = std::clamp(v[kDamping], 0.f, 1.f);
    s.predelayMs = std::clamp(v[kPredelay], 0.f, 200.f);
    s.width      = std::clamp(v[kWidth], 0.f, 1.f);
    s.mix        = std::clamp(v[kMix], 0.f, 1.f);
    s.type       = static_cast<int>(std::clamp(v[kType], 0.f, 3.f) + 0.5f);

    const int preWant = std::min(
        static_cast<int>(s.predelayMs * 0.001f * static_cast<float>(s.sampleRate)),
        s.preL.cap > 0 ? s.preL.cap - 1 : 0);
    s.preSamples = preWant;

    refreshTables(s);
}

void process(void* st, float* L, float* R, PFrames frames, const ScParams&) {
    auto& s = *static_cast<State*>(st);
    if (!s.apL[0].buf) return;
    refreshTables(s);

    const int n = static_cast<int>(frames);
    const float widthMix = (1.f - s.width) * 0.5f;
    const float mix = s.mix;
    const int last = kNumCombs - 1;

    float lpL = s.lpL, lpR = s.lpR;
    float oldL = s.oldL, oldR = s.oldR;
    float phase = s.lfoPhase;
    const float lfoInc = s.lfoInc;
    double sumSq = 0.0;

    for (int i = 0; i < n; ++i) {
        const float lfo = std::sin(phase);   // -1..1
        phase += lfoInc; if (phase > 2.f * kPi) phase -= 2.f * kPi;

        const float inL = L[i], inR = R[i];

        // Пре-дилей.
        float pl = inL, pr = inR;
        if (s.preSamples > 0) {
            pl = s.preL.readF(static_cast<float>(s.preSamples));
            pr = s.preR.readF(static_cast<float>(s.preSamples));
            int wl = s.preL.write, wrr = s.preR.write;
            s.preL.buf[wl] = inL;  if (++wl  >= s.preL.cap) wl  = 0; s.preL.write = wl;
            s.preR.buf[wrr] = inR; if (++wrr >= s.preR.cap) wrr = 0; s.preR.write = wrr;
        }

        // Перекрёстная связь L↔R берётся с выхода ЦЕПОЧКИ (oldL/oldR) —
        // она уже содержит затухание из fbL[last]. Добавляем вход.
        float xl = pl + oldR;
        float xr = pr + oldL;
        float outL = 0.f, outR = 0.f;

        for (int c = 0; c < kNumCombs; ++c) {
            // Модуляция длины (~1%).
            const float mdL = static_cast<float>(s.apL[c].active) * (1.f + 0.010f * lfo);
            const float mdR = static_cast<float>(s.apR[c].active) * (1.f + 0.010f * lfo);

            // Читаем задержанный сигнал.
            const float rawL = s.apL[c].readF(mdL);
            const float rawR = s.apR[c].readF(mdR);

            // Демпфирование per-звено: one-pole lowpass на ЗАДЕРЖАННОМ сигнале.
            // ВЧ затухают быстрее, общий уровень не меняется (DC gain=1).
            s.dampL[c] = rawL * (1.f - s.dampCoef) + s.dampL[c] * s.dampCoef;
            s.dampR[c] = rawR * (1.f - s.dampCoef) + s.dampR[c] * s.dampCoef;
            const float dL = s.dampL[c];
            const float dR = s.dampR[c];

            // Канонический Schroeder allpass (единство усиления):
            //   y = -g*x + d;   buf_in = x + g*y.
            // (Старая форма buf=x+g*d — comb с усилением (1+g²)/(1-g²)>1 и рост.)
            const float g = s.fbL[c];
            const float gr = s.fbR[c];
            const float yL = -g * xl + dL;
            const float yR = -gr * xr + dR;

            int wl = s.apL[c].write;
            s.apL[c].buf[wl] = xl + g * yL;
            if (++wl >= s.apL[c].cap) wl = 0;
            s.apL[c].write = wl;
            int wrr = s.apR[c].write;
            s.apR[c].buf[wrr] = xr + gr * yR;
            if (++wrr >= s.apR[c].cap) wrr = 0;
            s.apR[c].write = wrr;

            if (c == 2) { outL = yL; outR = yR; }
            xl = yL;
            xr = yR;
        }
        // Кросс-обратная связь: выход последнего звена, ослабленный глобальным
        // loopFb (из времени затухания). Суммарный контур устойчив: каждая
        // перекрёстная проходка добавляет <1 от decay.
        oldL = xl * s.loopFb;
        oldR = xr * s.loopFb;

        // Стерео-ширина.
        const float wl = outL + (outR - outL) * widthMix;
        const float wr = outR + (outL - outR) * widthMix;

        L[i] = inL * (1.f - mix) + wl * mix;
        R[i] = inR * (1.f - mix) + wr * mix;
        sumSq += static_cast<double>(wl) * wl + static_cast<double>(wr) * wr;
        (void)last;
    }

    s.lpL = lpL; s.lpR = lpR;
    s.oldL = oldL; s.oldR = oldR;
    s.lfoPhase = phase;
    s.meterWet = sumSq > 1e-12
        ? static_cast<float>(10.0 * std::log10(sumSq / (2.0 * n)))
        : -120.f;
}

int latency(const void*) { return 0; }

float meter(const void* st, int idx) {
    const auto& s = *static_cast<const State*>(st);
    return idx == kMeterWet ? s.meterWet : 0.f;
}

void processMono(void* st, float* buf, PFrames frames, const ScParams& sc) {
    process(st, buf, buf, frames, sc);
}

const ParamDesc kParams[kNumParams] = {
    { "size",     0.0f,   1.0f,  0.5f, 0, 0, "" },
    { "decay",    0.2f,  20.0f,  2.0f, 0, 1, "s" },
    { "damping",  0.0f,   1.0f,  0.5f, 0, 0, "" },
    { "predelay", 0.0f, 200.0f,  0.0f, 0, 1, "ms" },
    { "width",    0.0f,   1.0f,  1.0f, 0, 0, "" },
    { "mix",      0.0f,   1.0f,  0.3f, 0, 0, "" },
    { "type",     0.0f,   3.0f,  1.0f, 1, 0, "" },
};

const MeterDesc kMeters[1] = { { "wet", "dB" } };

const KernelDesc kDesc = {
    "reverb",
    kNumParams,
    1,
    static_cast<uint32_t>(sizeof(State)),
    kParams,
    kMeters,
    &init,
    &reset,
    &set,
    &process,
    &processMono,
    &latency,
    &meter,
    &destroy,
};

} // namespace

const KernelDesc& reverbDesc() { return kDesc; }

} // namespace mixg::dsp
