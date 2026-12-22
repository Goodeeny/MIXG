#include "dsp/Gate.h"

#include <algorithm>
#include <cmath>

namespace mixg::dsp {

namespace {

using namespace gateparam;

struct State {
    int sampleRate = 48000;

    // Параметры (как в livemixer).
    float thresholdDb = -40.f;
    float rangeDb     = 60.f;
    float attackMs    = 1.f;
    float releaseMs   = 120.f;
    float holdMs      = 0.f;
    float zone        = 0.f;   // 0..1
    float hyst        = 0.f;   // 0..1
    float dryDb       = -80.f; // dry/wet: dry, дБ (-80 = выкл)
    float wetDb       = 0.f;   // dry/wet: wet, дБ (0 = unity)
    float dryLin      = 0.f;
    float wetLin      = 1.f;

    // Производные (пересчёт только при изменении параметра).
    float thrLin      = 0.f;
    float rangeLin    = 1.f;
    float atkCoef     = 0.f;
    float relCoef     = 1.f;
    float holdSamples = 0.f;
    float zoneStart   = 0.f, zoneEnd = 0.f;
    float hystStart   = 0.f, hystEnd = 0.f;
    float cThr = 999.f, cRange = 999.f, cAtk = -1.f, cRel = -1.f, cHold = -1.f,
          cZone = -1.f, cHyst = -1.f, cZoneThr = -999.f;
    bool  valid = false;

    // Sidechain key-фильтр.
    float kfB0 = 1.f, kfB1 = 0.f, kfB2 = 0.f, kfA1 = 0.f, kfA2 = 0.f;
    float kfZ1 = 0.f, kfZ2 = 0.f;
    float kfPrevFreq = -1.f, kfPrevQ = -1.f;
    int   kfPrevMode = -1;

    // Рабочее состояние.
    float env         = 0.f;
    float gain        = 1.f;
    float holdCounter = 0.f;
    bool  open        = false;

    // Метры (на блок).
    float meterGr   = 0.f;
    float meterEnv  = -120.f;
    float meterOpen = 0.f;
    float meterIn   = -120.f;
    float meterSc   = -120.f;
    float meterOut  = -120.f;

    // История уровней (пики для UI): 4 канала × 512 блоков — окно шире.
    // capture() отдаёт [in, sc, gr, out] × 512 (свежие в конце).
    static constexpr int kHistLen = 512;
    float histIn[kHistLen]  = {0};
    float histSc[kHistLen]  = {0};
    float histGr[kHistLen]  = {0};
    float histOut[kHistLen] = {0};
    int   histPos = 0;
};

inline float dbToLin(float db) {
    return db <= -100.f ? 0.f : std::pow(10.f, db * 0.05f);
}

inline void updateKeyFilter(State& g, const ScParams& sc) {
    if (sc.keyMode == 0) {
        g.kfB0 = 1.f; g.kfB1 = g.kfB2 = g.kfA1 = g.kfA2 = 0.f;
        g.kfPrevMode = 0;
        return;
    }
    if (sc.keyFreq == g.kfPrevFreq && sc.keyQ == g.kfPrevQ && sc.keyMode == g.kfPrevMode) return;
    g.kfPrevFreq = sc.keyFreq; g.kfPrevQ = sc.keyQ; g.kfPrevMode = sc.keyMode;

    const float w0 = 2.f * 3.14159265358979f * sc.keyFreq / g.sampleRate;
    const float alpha = std::sin(w0) / (2.f * sc.keyQ);
    const float cw = std::cos(w0);
    float b0, b1, b2;
    if (sc.keyMode == 1) {          // BP
        b0 = alpha; b1 = 0.f; b2 = -alpha;
    } else if (sc.keyMode == 2) {   // LP
        b0 = (1.f - cw) * 0.5f; b1 = 1.f - cw; b2 = b0;
    } else {                        // HP
        b0 = (1.f + cw) * 0.5f; b1 = -(1.f + cw); b2 = b0;
    }
    const float a0 = 1.f + alpha;
    const float a1 = -2.f * cw;
    const float a2 = 1.f - alpha;
    g.kfB0 = b0 / a0; g.kfB1 = b1 / a0; g.kfB2 = b2 / a0;
    g.kfA1 = a1 / a0; g.kfA2 = a2 / a0;
}

// Пересчёт производных. Обновляет кэши только при изменении параметров.
inline void refreshDerived(State& g) {
    if (!g.valid || g.thresholdDb != g.cThr) { g.cThr = g.thresholdDb; g.thrLin = dbToLin(g.thresholdDb); }
    if (!g.valid || g.rangeDb != g.cRange)   { g.cRange = g.rangeDb;   g.rangeLin = dbToLin(-g.rangeDb); }
    if (!g.valid || g.attackMs != g.cAtk)    { g.cAtk = g.attackMs;    g.atkCoef = std::exp(-1.f / (g.attackMs * 0.001f * g.sampleRate)); }
    if (!g.valid || g.releaseMs != g.cRel)   { g.cRel = g.releaseMs;   g.relCoef = std::exp(-1.f / (g.releaseMs * 0.001f * g.sampleRate)); }
    if (!g.valid || g.holdMs != g.cHold)     { g.cHold = g.holdMs;     g.holdSamples = g.holdMs * 0.001f * g.sampleRate; }

    // Зона/гистерезис (как LSP Gate). Отдельный кэш порога: он выше уже
    // обновлён, иначе при смене threshold зона не пересчитается.
    const float zoneThr = g.thresholdDb;
    if (!g.valid || g.zone != g.cZone || g.hyst != g.cHyst || zoneThr != g.cZoneThr) {
        g.cZone = g.zone; g.cHyst = g.hyst; g.cZoneThr = zoneThr;
        const float z = std::clamp(g.zone, 0.f, 0.999f);
        const float h = std::clamp(g.hyst, 0.f, 0.999f);
        const float thrOpen  = g.thrLin;
        const float thrClose = thrOpen * (1.f - h);
        // z / h — доли от порога. Оба нуля → ступенька ровно на пороге:
        // выше — открыт, ниже — закрыт. zoneGain() различает вырожденный
        // интервал (x0 == x1) и в нём возвращает RANGE, а не 1.
        //
        // Раньше зона и гистерезис были жёстко завязаны друг на друга
        // (hystStart считался от thrClose*(1-z)), из-за чего при zone=0 или
        // hyst=0 кривая открытия совпадала с прямой gain=1 на всём диапазоне
        // выше порога, и гейт никогда не закрывался.
        g.zoneEnd   = thrOpen;
        g.zoneStart = thrOpen * (1.f - z);
        g.hystEnd   = thrClose;
        g.hystStart = thrClose * (1.f - z);
    }
    g.valid = true;
}

bool init(void* st, int sr) {
    auto& g = *static_cast<State*>(st);
    g.sampleRate = sr > 0 ? sr : 48000;
    g.env = 0.f; g.gain = 1.f; g.holdCounter = 0.f; g.open = false;
    g.valid = false;
    g.kfPrevFreq = -1.f;
    refreshDerived(g);
    return true;
}

// Ядро не выделяет память в init — освобождать нечего.
void destroy(void*) {}

void reset(void* st) {
    auto& g = *static_cast<State*>(st);
    g.env = 0.f; g.gain = 1.f; g.holdCounter = 0.f; g.open = false;
    g.kfZ1 = g.kfZ2 = 0.f;
}

void set(void* st, const float* v, bool /*bypass*/) {
    auto& g = *static_cast<State*>(st);
    g.thresholdDb = v[kThreshold];
    g.rangeDb     = v[kRange];
    g.attackMs    = std::max(0.1f, v[kAttack]);
    g.releaseMs   = std::max(1.f, v[kRelease]);
    g.holdMs      = std::max(0.f, v[kHold]);
    g.zone        = std::clamp(v[kZone], 0.f, 1.f);
    g.hyst        = std::clamp(v[kHyst], 0.f, 1.f);
    g.dryDb = std::clamp(v[kDry], -80.f, 6.f);
    g.wetDb = std::clamp(v[kWet], -80.f, 6.f);
    g.dryLin = g.dryDb <= -79.5f ? 0.f : std::pow(10.f, g.dryDb / 20.f);
    g.wetLin = g.wetDb <= -79.5f ? 0.f : std::pow(10.f, g.wetDb / 20.f);
    refreshDerived(g);
}

void process(void* st, float* L, float* R, PFrames frames, const ScParams& sc) {
    auto& g = *static_cast<State*>(st);
    refreshDerived(g);
    const int n = static_cast<int>(frames);

    const float rangeLin    = g.rangeLin;
    // Коэффициенты экспоненты считаются НА СЭМПЛ (init/set), адетектор/гейн
    // обновляются раз в блок → переводим их на длину блока: a^N = exp(N*ln a).
    // Без этого release "120 ms" при блоке 512 растягивался в ~6 раз (на 40
    // тихих блоках env падал на 3% → гейт не закрывался никогда).
    const float atkCoef     = std::exp(static_cast<float>(n) * std::log(g.atkCoef));
    const float relCoef     = std::exp(static_cast<float>(n) * std::log(g.relCoef));
    const float holdSamples = g.holdSamples;
    const float zoneStart   = g.zoneStart, zoneEnd = g.zoneEnd;
    const float hystStart   = g.hystStart, hystEnd = g.hystEnd;

    // Лог-домен постоянных зоны/гистерезиса — один раз на блок.
    // Инвариант: зона — это [thr*(1-zone), thr], гистерезис — [thr*(1-hyst), thr].
    // При zone=0 или hyst=0 интервал вырождается в точку на пороге;
    // такие кривые — ступенька (ниже — RANGE, на/выше — 1).
    const float openLogSt = zoneStart > 1e-9f ? std::log(zoneStart) : -20.7233f;
    const float openLogEn = zoneEnd   > 1e-9f ? std::log(zoneEnd)   : -20.7233f;
    const bool  openIsStep = !(zoneEnd > zoneStart * 1.0001f);
    const float openInvD  = openIsStep ? 0.f : 1.f / (openLogEn - openLogSt);
    const float hystLogSt = hystStart > 1e-9f ? std::log(hystStart) : -20.7233f;
    const float hystLogEn = hystEnd   > 1e-9f ? std::log(hystEnd)   : -20.7233f;
    const bool  hystIsStep = !(hystEnd > hystStart * 1.0001f);
    const float hystInvD  = hystIsStep ? 0.f : 1.f / (hystLogEn - hystLogSt);

    // Кривая зоны: ниже x0 — range, от x1 и выше — 1, между — лог-интерполяция.
    // isStep — вырожденный интервал: строгая ступенька на пороге.
    auto zoneGain = [rangeLin](float x, float x0, float x1, bool isStep,
                               float logX0, float invD) -> float {
        if (isStep) return x >= x1 ? 1.f : rangeLin;
        if (x >= x1) return 1.f;
        if (x <= x0) return rangeLin;
        const float k = (std::log(x) - logX0) * invD;
        return rangeLin + (1.f - rangeLin) * k;
    };

    const bool useSc = sc.active && sc.buffer != nullptr;
    // Sidechain OFF (keyOff) — ключа нет: метр/история SC = тишина
    // (как в компрессоре comp); SELF/нет ключа — SC = свой вход.
    const bool scOff = !useSc && sc.keyOff;
    if (useSc) updateKeyFilter(g, sc);

    const float dryLin = g.dryLin;
    const float wetLin = g.wetLin;

    // Огибающая детектора по основному пути — пик моно-суммы за блок.
    // Атака — мгновенно к пику блока, release — экспонента к пику блока.
    // Ветки явные (if/else), а не тернарник: тернарник с одинаковым именем
    // поля (g.env) по обе стороны читался дважды в непредсказуемом порядке.
    if (!useSc) {
        float blockPeak = 0.f;
        for (int i = 0; i < n; ++i) {
            const float a = std::fabs((L[i] + R[i]) * 0.5f);
            if (a > blockPeak) blockPeak = a;
        }
        const float prevEnv = g.env;
        if (blockPeak > prevEnv) g.env = blockPeak;
        else                     g.env = relCoef * prevEnv + (1.f - relCoef) * blockPeak;
    }

    float minGain = 1.f;
    float blockIn = 0.f;     // пик входа
    float blockSc = 0.f;     // пик ключа (сайдчейн или свой)
    float blockOut = 0.f;    // пик выхода

    for (int i = 0; i < n; ++i) {
        {
            const float al = std::fabs(L[i]);
            const float ar = std::fabs(R[i]);
            const float pk = al > ar ? al : ar;
            if (pk > blockIn) blockIn = pk;
            if (!useSc && !scOff && pk > blockSc) blockSc = pk;   // SELF/свой вход
        }
        if (useSc) {
            float k = sc.buffer[i] * sc.keyGain;
            if (sc.keyMode != 0) {
                const float y = g.kfB0 * k + g.kfZ1;
                g.kfZ1 = g.kfB1 * k - g.kfA1 * y + g.kfZ2;
                g.kfZ2 = g.kfB2 * k - g.kfA2 * y;
                k = y;
            }
            const float key = std::fabs(k);
            if (key > blockSc) blockSc = key;
            // Per-sample огибающая (в цикле по сэмплам!) → per-sample relCoef,
            // а не блочный relCoef (он в N раз быстрее: release сжимался в N раз).
            const float relPer = g.relCoef;
            if (key > g.env) g.env = key;
            else             g.env = relPer * g.env + (1.f - relPer) * key;
        }

        // Двухкурсовый гистерезис.
        if (!g.open) {
            if (g.env > zoneEnd) g.open = true;
        } else {
            if (g.env < hystStart) g.open = false;
        }

        // Целевой gain по кривой текущего курса (плавно, без ступеньки).
        const float target = g.open
            ? zoneGain(g.env, zoneStart, zoneEnd, openIsStep, openLogSt, openInvD)
            : zoneGain(g.env, hystStart, hystEnd, hystIsStep, hystLogSt, hystInvD);

        // hold удерживает только закрытие.
        // Сглаживание gain — ПОСЭМПЛОВО (в цикле!), поэтому коэффициенты
        // per-sample (g.atkCoef / g.relCoef), а НЕ блочные (atkCoef/relCoef):
        // блочные в N раз быстрее — gain прыгал на весь range за один блок
        // (щелчки при запирании/открытии при attack=10 мс и более).
        if (target < g.gain) {
            if (g.holdCounter < holdSamples) g.holdCounter += 1.f;
            else g.gain = g.atkCoef * g.gain + (1.f - g.atkCoef) * target;
        } else {
            g.holdCounter = 0.f;
            g.gain = g.relCoef * g.gain + (1.f - g.relCoef) * target;
        }

        if (g.gain < minGain) minGain = g.gain;
        // Dry/wet: out = in*dry + (in*gateGain)*wet.
        const float mixg = dryLin + g.gain * wetLin;
        L[i] *= mixg;
        R[i] *= mixg;
        const float ao = std::fabs(L[i]) > std::fabs(R[i]) ? std::fabs(L[i]) : std::fabs(R[i]);
        if (ao > blockOut) blockOut = ao;
    }

    g.meterGr   = minGain > 1e-9f ? 20.f * std::log10(minGain) : -120.f;
    g.meterEnv  = g.env > 1e-9f ? 20.f * std::log10(g.env) : -120.f;
    g.meterOpen = g.open ? 1.f : 0.f;
    g.meterIn   = blockIn  > 1e-9f ? 20.f * std::log10(blockIn)  : -120.f;
    g.meterSc   = blockSc  > 1e-9f ? 20.f * std::log10(blockSc)  : -120.f;
    g.meterOut  = blockOut > 1e-9f ? 20.f * std::log10(blockOut) : -120.f;
    const int hp = g.histPos;
    g.histIn[hp] = blockIn; g.histSc[hp] = blockSc; g.histGr[hp] = g.meterGr > 0.f ? 0.f : -g.meterGr;
    g.histOut[hp] = blockOut;
    g.histPos = (hp + 1) % State::kHistLen;
}

int latency(const void*) { return 0; }

float meter(const void* st, int idx) {
    const auto& g = *static_cast<const State*>(st);
    switch (idx) {
        case kMeterGr:   return g.meterGr;
        case kMeterEnv:  return g.meterEnv;
        case kMeterOpen: return g.meterOpen;
        case kMeterIn:   return g.meterIn;
        case kMeterSc:   return g.meterSc;
        case kMeterOut:  return g.meterOut;
        default:         return 0.f;
    }
}

// Снимок истории уровней для «бегущей волны» в UI.
// Формат: 4 × kHistLen значений (in, sc, gr (дБ, >=0), out), свежие — в конце.
int capture(const void* st, float* out, int max) {
    const auto& g = *static_cast<const State*>(st);
    const int N = State::kHistLen;
    const int need = N * 4;
    if (!out || max < need) return 0;
    const int pos = g.histPos;
    for (int i = 0; i < N; ++i) {
        const int k = (pos + i) % N;
        out[i]         = g.histIn[k];
        out[N + i]     = g.histSc[k];
        out[2 * N + i] = g.histGr[k];
        out[3 * N + i] = g.histOut[k];
    }
    return need;
}

const ParamDesc kParams[kNumParams] = {
    { "threshold", -80.f,  24.f, -40.f, 0, 0, "dB" },
    { "range",       0.f,  96.f,  60.f, 0, 0, "dB" },
    { "attack",      0.1f, 200.f,  1.f, 0, 1, "ms" },
    { "release",     1.f, 2000.f, 120.f, 0, 1, "ms" },
    { "hold",        0.f,  500.f,  0.f, 0, 0, "ms" },
    { "zone",        0.f,    1.f,  0.f, 0, 0, ""   },
    { "hysteresis",  0.f,    1.f,  0.f, 0, 0, ""   },
    { "dry",       -80.f,   6.f, -80.f, 0, 0, "dB" },
    { "wet",       -80.f,   6.f,   0.f, 0, 0, "dB" },
};

const MeterDesc kMeters[kNumMeters] = {
    { "gain_reduction", "dB" },
    { "envelope",       "dB" },
    { "open",           ""   },
    { "input_level",    "dB" },
    { "sidechain_level","dB" },
    { "output_level",   "dB" },
};

// Моно-вариант: гейт работает по моно-сумме (|L|+|R|)/2 и применяет один
// гейн к обоим каналам. В моно-канале каналы одинаковы — второй проход
// не нужен, но и вреда от него нет: просто отдаём тот же буфер.
void processMono(void* st, float* buf, PFrames frames, const ScParams& sc) {
    process(st, buf, buf, frames, sc);
}

const KernelDesc kDesc = {
    "gate",
    kNumParams,
    kNumMeters,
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
    0, nullptr, nullptr, &capture,
};

} // namespace

const KernelDesc& gateDesc() { return kDesc; }

} // namespace mixg::dsp
