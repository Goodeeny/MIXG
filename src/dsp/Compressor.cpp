#include "dsp/Compressor.h"

#include <algorithm>
#include <cmath>

namespace mixg::dsp {

namespace {

using namespace compparam;

constexpr float kPi     = 3.14159265358979f;
constexpr float kSqrt1_2 = 0.70710678118654752f;   // 1/sqrt(2)
constexpr float kTau70    = 0.29289321881345247f;  // 1 - 1/sqrt(2) ≈ 0.2929

// Коэффициент сглаживания по LSP: за время `ms` огибающая проходит 1/sqrt2 шага.
// 0 для невалидного времени (мгновенный отклик).
inline float ballisticsCoef(float ms, int sampleRate) noexcept {
    if (ms <= 0.0f || sampleRate <= 0) return 1.0f;
    const float n = ms * static_cast<float>(sampleRate) * 0.001f;
    if (n <= 0.0f) return 1.0f;
    return 1.0f - std::exp(std::log(kTau70) / n);
}

// Кубический Эрмит: y(t) на отрезке, заданный значениями и наклонами на концах.
// t in [0,1]; y0/y1 — значения, m0/m1 — наклоны (по t).
inline float hermite(float t, float y0, float y1, float m0, float m1) noexcept {
    const float t2 = t * t;
    const float t3 = t2 * t;
    return (2.f * t3 - 3.f * t2 + 1.f) * y0 +
           (t3 - 2.f * t2 + t) * m0 +
           (-2.f * t3 + 3.f * t2) * y1 +
           (t3 - t2) * m1;
}

// Одно колено компрессорной кривой в ЛОГ-домене.
// Границы — в лог-амплитуде (ln); снаружи применяется линейный наклон.
struct Knee {
    float logStart = 0.f;
    float logEnd   = 0.f;
    float gainAt0  = 1.f;    // значение передачи ниже колена (линейное)
    float outStart = 0.f;    // ln(амплитуды) на входе в колено
    float outEnd   = 0.f;    // ln(амплитуды) на выходе из колена
    float slope    = 0.f;    // наклон передачи выше колена
    float intercept = 0.f;   // ln(амплитуды) в нуле наклона
    bool  active   = false;

    // Передача (отношение выхода к входу) в точке x (ln-домен).
    inline float transfer(float lx) const noexcept {
        if (!active) return gainAt0;
        if (lx <= logStart) return gainAt0;
        if (lx >= logEnd)   return std::exp(lx * slope + intercept - lx);
        const float t = (lx - logStart) / (logEnd - logStart);
        const float y = hermite(t, outStart, outEnd, /*m0*/0.0f, (logEnd - logStart) * slope);
        return std::exp(y - lx);
    }
};

struct State {
    int sampleRate = 48000;

    // Параметры.
    float threshDb  = -18.f;
    float ratio     = 4.f;
    float attackMs  = 5.f;
    float releaseMs = 80.f;
    float makeupDb  = 0.f;
    float kneeDb    = 6.f;
    	float holdMs    = 0.f;
    	uint8_t detectRms = 0;   // 0 = пик, 1 = RMS
    	float dryDb     = -80.f; // dry/wet: dry в дБ (-80 = выкл)
    	float wetDb     = 0.f;   // wet в дБ (0 = unity)
    	float dryLin    = 0.f;
    	float wetLin    = 1.f;

    // Производные.
    float tauAttack  = 0.f;
    float tauRelease = 0.f;
    float makeupLin  = 1.f;
    int   holdSamples = 0;
    Knee  knee;
    float cAtk = -1.f, cRel = -1.f, cMakeup = -1.f, cHold = -1.f;
    float cThr = 0.f, cRatio = 0.f, cKneeDb = -1.f;
    bool  valid = false;
    float linStart = 0.f;   // амплитуда входа на пороге — быстрый skip ниже
    float relThresh = 0.f;  // LSP release-threshold: ниже него спад идёт tauAttack (быстрый recovery)

    // Огибающая.
    float env  = 0.f;
    float peak = 0.f;
    int   holdCounter = 0;

    // Sidechain key-фильтр.
    float kfB0 = 1.f, kfB1 = 0.f, kfB2 = 0.f, kfA1 = 0.f, kfA2 = 0.f;
    float kfZ1 = 0.f, kfZ2 = 0.f;
    float kfPrevFreq = -1.f, kfPrevQ = -1.f;
    int   kfPrevMode = -1;

    // Метры.
    float meterGr  = 0.f;
    float meterEnv = -120.f;
    float meterIn  = -120.f;
    float meterSc  = -120.f;
    float meterOut = -120.f;

    // История уровней (пики для UI): 4 канала × 512 блоков — окно шире
    // (не каждый семпл). capture() отдаёт [in, sc, gr, out] × 512.
    static constexpr int kHistLen = 512;
    float histIn[kHistLen]  = {0};
    float histSc[kHistLen]  = {0};
    float histGr[kHistLen]  = {0};
    float histOut[kHistLen] = {0};
    int   histPos = 0;
};

inline void updateKeyFilter(State& c, const ScParams& sc) {
    if (sc.keyMode == 0) {
        c.kfB0 = 1.f; c.kfB1 = c.kfB2 = c.kfA1 = c.kfA2 = 0.f;
        c.kfPrevMode = 0;
        return;
    }
    if (sc.keyFreq == c.kfPrevFreq && sc.keyQ == c.kfPrevQ && sc.keyMode == c.kfPrevMode) return;
    c.kfPrevFreq = sc.keyFreq; c.kfPrevQ = sc.keyQ; c.kfPrevMode = sc.keyMode;

    const float w0 = 2.f * kPi * sc.keyFreq / c.sampleRate;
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
    c.kfB0 = b0 / a0; c.kfB1 = b1 / a0; c.kfB2 = b2 / a0;
    c.kfA1 = a1 / a0; c.kfA2 = a2 / a0;
}

inline void refreshDerived(State& c) {
    if (!c.valid || c.attackMs != c.cAtk) {
        c.cAtk = c.attackMs;
        c.tauAttack = ballisticsCoef(c.attackMs, c.sampleRate);
    }
    if (!c.valid || c.releaseMs != c.cRel) {
        c.cRel = c.releaseMs;
        c.tauRelease = ballisticsCoef(c.releaseMs, c.sampleRate);
    }
    if (!c.valid || c.makeupDb != c.cMakeup) {
        c.cMakeup = c.makeupDb;
        c.makeupLin = std::pow(10.f, c.makeupDb * 0.05f);
    }
    if (!c.valid || c.holdMs != c.cHold) {
        c.cHold = c.holdMs;
        c.holdSamples = static_cast<int>(c.holdMs * 0.001f * static_cast<float>(c.sampleRate));
    }

    // Release-threshold (LSP): ниже этого уровня огибающая восстанавливается
    // attack-коэффициентом — снимает «залипание» хвоста, которое на шуме
    // читается как pumping. Берём его на ~24 dB ниже порога сжатия.
    {
        const float rt = std::pow(10.f, std::max(-120.f, c.threshDb - 24.f) * 0.05f);
        c.relThresh = rt;
    }

    // Кривая (downward).
    if (!c.valid || c.threshDb != c.cThr || c.ratio != c.cRatio || c.kneeDb != c.cKneeDb) {
        c.cThr = c.threshDb; c.cRatio = c.ratio; c.cKneeDb = c.kneeDb;

        const float th    = std::pow(10.f, c.threshDb * 0.05f);   // порог в амплитуде
        const float ratio = std::max(1.0f, c.ratio);
        const float rr    = 1.0f / ratio;

        // knee как отношение: ±sqrt(10^(kneeDb/20)) вокруг порога.
        const float k  = std::pow(10.f, std::max(0.0f, c.kneeDb) * 0.05f * 0.5f);
        const float kStart = th / k;   // ниже порога
        const float kEnd   = th * k;   // выше порога
        const float logThr = std::log(th);

        Knee& kn = c.knee;
        kn.active = (c.kneeDb > 1e-3f) && (kStart > 0.f);

        if (kn.active) {
            const float logStart = std::log(kStart);
            const float logEnd   = std::log(kEnd);
            kn.logStart = logStart;
            kn.logEnd   = logEnd;
            kn.outStart = logStart;
            // Выход колена в лог-домене: y = lt + (lx − lt)·rr.
            kn.outEnd   = logThr + (logEnd - logThr) * rr;
            kn.gainAt0  = 1.f;
            kn.slope    = rr;
            kn.intercept = 0.f;
            c.linStart  = kStart;
        } else {
            // Жёсткий порог: ниже — прозрачно, выше — наклон rr, стартуя с lt.
            kn.active = false;
            kn.logStart = logThr;
            kn.logEnd   = logThr;
            kn.gainAt0  = 1.f;
            kn.outStart = logThr;
            kn.outEnd   = logThr;
            kn.slope    = rr;
            c.linStart  = th;
        }
    }
    c.valid = true;
}

// Передача по кривой в ЛОГ-домене.
//   below  → 1 (прозрачно)
//   above  → exp(lx·rr − lx)   (наклон 1/ratio)
//   внутри → кубический Эрмит между (logStart, logStart) и (logEnd, outEnd)
// Передача по кривой в ЛОГ-домене.
//
// Классическая компрессорная кривая (downward):
//   y = lx                                   при lx <= lt
//   y = lt + (lx - lt) * (1/ratio)           при lx >  lt
// передача g = exp(y - lx).
//
// В колене — кубический Эрмит между (logStart, logStart) и (logEnd, outEnd)
// с наклоном rr на выходе.
inline float transferAt(const State& c, float lx) noexcept {
    const Knee& kn = c.knee;
    if (lx <= kn.logStart) return 1.f;
    if (!kn.active) {
        // Жёсткий порог: для lx выше logStart (== logThr).
        const float over = lx - kn.logStart;
        return std::exp(over * (kn.slope - 1.f));
    }
    if (lx >= kn.logEnd) return std::exp(kn.outEnd + (lx - kn.logEnd) * kn.slope - lx);

    const float t = (lx - kn.logStart) / (kn.logEnd - kn.logStart);
    const float y = hermite(t, kn.logStart, kn.outEnd, 0.f, (kn.logEnd - kn.logStart) * kn.slope);
    return std::exp(y - lx);
}

inline float curveTransfer(const State& c, float lin) noexcept {
    return transferAt(c, std::log(std::max(lin, 1e-9f)));
}

bool init(void* st, int sr) {
    auto& c = *static_cast<State*>(st);
    c.sampleRate = sr > 0 ? sr : 48000;
    c.env = 0.f; c.peak = 0.f; c.holdCounter = 0;
    c.valid = false;
    c.kfPrevFreq = -1.f;
    refreshDerived(c);
    return true;
}

// Ядро не выделяет память в init — освобождать нечего.
void destroy(void*) {}

void reset(void* st) {
    auto& c = *static_cast<State*>(st);
    c.env = 0.f; c.peak = 0.f; c.holdCounter = 0;
    c.kfZ1 = c.kfZ2 = 0.f;
}

void set(void* st, const float* v, bool /*bypass*/) {
    auto& c = *static_cast<State*>(st);
    c.threshDb  = std::clamp(v[kThreshold], -60.f, 24.f);
    c.ratio     = std::clamp(v[kRatio], 1.f, 20.f);
    c.attackMs  = std::clamp(v[kAttack], 0.1f, 200.f);
    c.releaseMs = std::clamp(v[kRelease], 1.f, 2000.f);
    c.makeupDb  = std::clamp(v[kMakeup], 0.f, 24.f);
    c.kneeDb    = std::clamp(v[kKnee], 0.f, 24.f);
    c.holdMs    = std::clamp(v[kHold], 0.f, 1000.f);
    c.detectRms = v[kDetect] >= 0.5f ? 1 : 0;
    c.dryDb = std::clamp(v[kDry], -80.f, 6.f);
    c.wetDb = std::clamp(v[kWet], -80.f, 6.f);
    c.dryLin = c.dryDb <= -79.5f ? 0.f : std::pow(10.f, c.dryDb / 20.f);
    c.wetLin = c.wetDb <= -79.5f ? 0.f : std::pow(10.f, c.wetDb / 20.f);
    refreshDerived(c);
}

void process(void* st, float* L, float* R, PFrames frames, const ScParams& sc) {
    auto& c = *static_cast<State*>(st);
    refreshDerived(c);
    const int n = static_cast<int>(frames);

    const float tauA = c.tauAttack;
    const float tauR = c.tauRelease;
    const float makeup = c.makeupLin;
    const float dryLin = c.dryLin;
    const float wetLin = c.wetLin;
    const bool  rms = c.detectRms != 0;

    const bool useSc = sc.active && sc.buffer != nullptr;
    // Sidechain OFF (keyOff) — ключа нет: метр/история SC = тишина
    // (а не копия собственного сигнала). SELF (keyOff=false, active=false)
    // — детектор по своему сигналу, SC = вход.
    const bool scOff = !useSc && sc.keyOff;
    if (useSc) updateKeyFilter(c, sc);

    float e     = c.env;
    float peak  = c.peak;
    int   hold  = c.holdCounter;
    const int holdLen = c.holdSamples;
    const float linStart = c.linStart;
    const float relThresh = c.relThresh;

    // --- Быстрый путь: весь блок ниже порога (без SC или без key-фильтра) ---
    // Тогда GR = 1 для всех сэмплов: не нужны ни log, ни exp, ни curve.
    // Баллистику всё равно прогоняем — она копеечная.
    //
    // Со sidechain с key-фильтром (keyMode != 0) путь НЕ применяем: фильтр
    // имеет состояние, которое нельзя «прокрутить на пробу». Без фильтра
    // (keyMode == 0) — ключ читается прямо, путь безопасен.
    if (!useSc || sc.keyMode == 0) {
        // Детектор — стерео-линкованный пик max(|L|,|R|) (или ключ — без SC).
        // Для равных каналов это |L|; для разбаланса/противофазы — честный
        // пик, а не mid-sum (L+R)/2, который занижал уровень и «ел» антифазный
        // сигнал.
        float blockMax = 0.f;   // пик сигнала L/R (метр in)
        float keyMax   = 0.f;   // пик детектора (свой или ключ)
        if (useSc) {
            const float kg = sc.keyGain;
            for (int i = 0; i < n; ++i) {
                const float al = std::fabs(L[i]);
                const float ar = std::fabs(R[i]);
                const float pkm = al > ar ? al : ar;
                if (pkm > blockMax) blockMax = pkm;
                const float kk = std::fabs(sc.buffer[i] * kg);
                if (kk > keyMax) keyMax = kk;
            }
        } else {
            for (int i = 0; i < n; ++i) {
                const float al = std::fabs(L[i]);
                const float ar = std::fabs(R[i]);
                const float s = al > ar ? al : ar;
                if (s > blockMax) blockMax = s;
            }
            keyMax = blockMax;
        }
        // В RMS-режиме огибающая живёт в домене мощности — сравниваем квадраты.
        const float maxLevel = keyMax;
        // Быстрый путь только когда И блок, И текущая огибающая ниже порога:
        // зажатый ранее (на громком звуке) env обязан до-отпускаться; если
        // просто пустить тихий блок по быстрому пути (gain = makeup сразу) —
        // это ступенька gain 0.3→1.4 на границе блока, слышна как «хрип»/
        // щелчок на тихих после громких. (Раньше для пика условие по env не
        // проверялось — только для RMS.)
        const bool envLow = rms ? (e <= linStart * linStart) : (e <= linStart);
        if (maxLevel <= linStart && envLow) {
            const float kg = useSc ? sc.keyGain : 1.f;
            for (int i = 0; i < n; ++i) {
                float s;
                if (useSc) {
                    s = std::fabs(sc.buffer[i] * kg);
                } else {
                    const float al = std::fabs(L[i]);
                    const float ar = std::fabs(R[i]);
                    s = al > ar ? al : ar;
                }
                if (rms) s *= s;
                const float d2 = s - e;
                if (d2 < 0.0f) {
                    if (hold > 0) --hold;
                    else {
                        // LSP: ниже release-threshold — быстрый recovery по tauAttack.
                        e += ((e > relThresh) ? tauR : tauA) * d2;
                        peak = e;
                    }
                } else {
                    e += tauA * d2;
                    if (e >= peak) { peak = e; hold = holdLen; }
                }
                // Ниже порога GR = 1, но makeup — тоже стерео.
                // Dry/wet: out = in*dry + (in*makeup)*wet.
                const float mixg = dryLin + makeup * wetLin;
                L[i] *= mixg;
                R[i] *= mixg;
            }
            c.env = e; c.peak = peak; c.holdCounter = hold;
            c.meterGr = 0.f;
            c.meterEnv = rms ? (e > 1e-9f ? 10.f * std::log10(e) : -120.f)
                             : (e > 1e-9f ? 20.f * std::log10(e) : -120.f);
            // in/sc/out: пик блока. SC: ключ OFF → тишина, SELF → свой вход.
            const float inPk  = blockMax;
            const float outPk = blockMax * (dryLin + makeup * wetLin);
            const float scPk  = useSc ? keyMax : (scOff ? 0.f : inPk);
            c.meterIn  = inPk  > 1e-9f ? 20.f * std::log10(inPk)  : -120.f;
            c.meterSc  = scPk  > 1e-9f ? 20.f * std::log10(scPk)  : -120.f;
            c.meterOut = outPk > 1e-9f ? 20.f * std::log10(outPk) : -120.f;
            const int hp = c.histPos;
            c.histIn[hp] = inPk; c.histSc[hp] = scPk; c.histGr[hp] = 0.f; c.histOut[hp] = outPk;
            c.histPos = (hp + 1) % State::kHistLen;
            return;
        }
    }

    float blockMaxGr = 0.f;   // пиковый GR за блок (для индикатора)
    float minG = 1.f;         // минимальный коэффициент в блоке — для метра
    float blockIn = 0.f;      // пик входа
    float blockSc = 0.f;      // пик ключа (сайдчейн или свой)
    float blockOut = 0.f;     // пик выхода

    for (int i = 0; i < n; ++i) {
        // --- 1. Детектор ---
        float s;
        {
            const float al = std::fabs(L[i]);
            const float ar = std::fabs(R[i]);
            const float pk = al > ar ? al : ar;
            if (pk > blockIn) blockIn = pk;
        }
        if (useSc) {
            float k = sc.buffer[i] * sc.keyGain;
            if (sc.keyMode != 0) {
                const float y = c.kfB0 * k + c.kfZ1;
                c.kfZ1 = c.kfB1 * k - c.kfA1 * y + c.kfZ2;
                c.kfZ2 = c.kfB2 * k - c.kfA2 * y;
                k = y;
            }
            s = std::fabs(k);
            if (s > blockSc) blockSc = s;
        } else {
            // Стерео-линкованный пик (LSP/Calf), не mid-sum.
            const float al = std::fabs(L[i]);
            const float ar = std::fabs(R[i]);
            s = al > ar ? al : ar;
            if (!scOff && s > blockSc) blockSc = s;   // SC OFF → метр ключа тишина
        }
        if (rms) s *= s;   // RMS-детектор работает по мощности

        // --- 2. Баллистика (LSP): рост — attack, спад — hold/release ---
        const float d = s - e;
        if (d < 0.0f) {
            if (hold > 0) {
                --hold;
            } else {
                // LSP: выше release-threshold — tauRelease, ниже — tauAttack.
                e += ((e > relThresh) ? tauR : tauA) * d;
                peak = e;
            }
        } else {
            e += tauA * d;
            if (e >= peak) {
                peak = e;
                hold = holdLen;
            }
        }

        // --- 3. Кривая ---
        // Для RMS уровень в dB считается от мощности: сравнение с порогом
        // идёт по амплитуде sqrt(power), поэтому сначала извлекаем корень.
        float level = e;
        if (rms) level = std::sqrt(std::max(level, 0.f));

        float g = 1.f;
        if (level > linStart) {
            g = curveTransfer(c, level);
            // curveTransfer возвращает exp(y - lx). Можем копить прямо в log-домене:
            // grDb = (lx - y) * 20/ln(10) = -ln(g) * 8.685889638f.
            // Но ln(g) = y - lx считается в transferAt — чтобы не дублировать,
            // проще один log10 на блок по минимуму g (см. ниже).
            if (g < minG) minG = g;
        }
        // ВАЖНО: КОМПРЕССИЯ — СТЕРЕО. Детектор работает по моно-сумме, но
        // усиление обязано применяться к ОБОИМ каналам одинаково — иначе
        // левый канал сжимается, правый нет: стерео-разница, «хрип слева».
        // (В Gate.cpp так и было, в Compressor.cpp — забыли правый.)
        const float gain = g * makeup;
        // Dry/wet: out = in*dry + (in*gain)*wet.
        const float mixg = dryLin + gain * wetLin;
        L[i] *= mixg;
        R[i] *= mixg;
        const float ao = std::fabs(L[i]) > std::fabs(R[i]) ? std::fabs(L[i]) : std::fabs(R[i]);
        if (ao > blockOut) blockOut = ao;
    }

    if (minG < 1.f)
        blockMaxGr = -20.f * std::log10(std::max(minG, 1e-6f));

    c.env = e;
    c.peak = peak;
    c.holdCounter = hold;
    c.meterGr  = blockMaxGr;
    if (rms) {
        // RMS: огибающая отслеживает мощность, индикатор — уровень в дБ мощности.
        c.meterEnv = e > 1e-9f ? 10.f * std::log10(e) : -120.f;
    } else {
        c.meterEnv = e > 1e-9f ? 20.f * std::log10(e) : -120.f;
    }
    c.meterIn  = blockIn  > 1e-9f ? 20.f * std::log10(blockIn)  : -120.f;
    c.meterSc  = blockSc  > 1e-9f ? 20.f * std::log10(blockSc)  : -120.f;
    c.meterOut = blockOut > 1e-9f ? 20.f * std::log10(blockOut) : -120.f;
    const int hp = c.histPos;
    c.histIn[hp] = blockIn; c.histSc[hp] = blockSc; c.histGr[hp] = blockMaxGr; c.histOut[hp] = blockOut;
    c.histPos = (hp + 1) % State::kHistLen;
}

int latency(const void*) { return 0; }

float meter(const void* st, int idx) {
    const auto& c = *static_cast<const State*>(st);
    switch (idx) {
        case kMeterGr:  return c.meterGr;
        case kMeterEnv: return c.meterEnv;
        case kMeterIn:  return c.meterIn;
        case kMeterSc:  return c.meterSc;
        case kMeterOut: return c.meterOut;
        default:        return 0.f;
    }
}

const ParamDesc kParams[kNumParams] = {
    { "threshold", -60.f,  24.f, -18.f, 0, 0, "dB" },
    { "ratio",       1.f,  20.f,   4.f, 0, 1, ":"  },
    { "attack",      0.1f,200.f,   5.f, 0, 1, "ms" },
    { "release",     1.f, 2000.f, 80.f, 0, 1, "ms" },
    { "makeup",      0.f,  24.f,   0.f, 0, 0, "dB" },
    { "knee",        0.f,  24.f,   6.f, 0, 0, "dB" },
    { "hold",        0.f,1000.f,   0.f, 0, 0, "ms" },
    { "detect",      0.f,   1.f,   0.f, 1, 0, ""   },   // 0 = пик, 1 = RMS
    { "dry",       -80.f,   6.f, -80.f, 0, 0, "dB" },
    { "wet",       -80.f,   6.f,   0.f, 0, 0, "dB" },
};

const MeterDesc kMeters[kNumMeters] = {
    { "gain_reduction", "dB" },
    { "envelope",       "dB" },
    { "input_level",    "dB" },
    { "sidechain_level","dB" },
    { "output_level",   "dB" },
};

// Снимок истории уровней (пики) для UI.
// Формат: 4 × kHistLen значений (in, sc, gr, out), свежие — в конце.
// Входные значения — линейные амплитуды (как в ролях in/out), gr — дБ.
int capture(const void* st, float* out, int max) {
    const auto& c = *static_cast<const State*>(st);
    const int N = State::kHistLen;
    const int need = N * 4;
    if (!out || max < need) return 0;
    const int pos = c.histPos;   // следующая позиция записи = самая старая
    for (int i = 0; i < N; ++i) {
        const int k = (pos + i) % N;
        out[i]        = c.histIn[k];
        out[N + i]    = c.histSc[k];
        out[2 * N + i]= c.histGr[k];
        out[3 * N + i]= c.histOut[k];
    }
    return need;
}

// Моно-вариант: детектор по одному каналу, гейн — тот же.
void processMono(void* st, float* buf, PFrames frames, const ScParams& sc) {
    process(st, buf, buf, frames, sc);
}

const KernelDesc kDesc = {
    "comp",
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

const KernelDesc& compDesc() { return kDesc; }

} // namespace mixg::dsp
