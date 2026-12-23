#include "dsp/RComp.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>

namespace mixg::dsp {

namespace {

using namespace rcompparam;

constexpr float kPi       = 3.14159265358979f;
constexpr float kMaxFreq  = 19999.0f;
constexpr float kHpLinear = 0.1f;
constexpr float kMaxThrLin = 10000.0f;
constexpr float kKneeCap  = 16.0f;
constexpr float kKneeSwitch = 0.25f;

constexpr int kMaxRmsMs  = 1000;
constexpr int kMaxPreMs  = 250;

// Кольцевой буфер: выделяется один раз в init (control-поток) на максимум;
// RT только читает/пишет. active — рабочая длина (может быть меньше cap).
// setActive() — RT-безопасный сброс длины/состояния (без memset): положение,
// сумма и счётчик обнуляются, а старые значения кольца не читаются, пока окно
// не наберётся заново (см. rmsRun: вычитаем buf[pos] только при count >= active).
struct Ring {
    float* buf = nullptr;
    int    cap = 0;
    int    active = 0;
    int    pos = 0;
    int    count = 0;    // сколько сэмплов положено после сброса (до active)
    float  sum = 0.0f;   // для RMS: сумма квадратов в окне

    bool alloc(int n) {
        release();
        if (n <= 0) return true;
        buf = new (std::nothrow) float[static_cast<size_t>(n)];
        if (!buf) return false;
        std::memset(buf, 0, sizeof(float) * static_cast<size_t>(n));
        cap = n;
        return true;
    }
    void release() { delete[] buf; buf = nullptr; cap = active = pos = count = 0; sum = 0.0f; }
    // Сброс активной длины и состояния (без перевыделения, без memset — RT-safe).
    void setActive(int n) {
        active = std::clamp(n, 0, cap);
        pos = 0;
        count = 0;
        sum = 0.0f;
    }
};

// RBJ биквадрат (LP/HP) для фильтра детектора.
struct Biquad {
    float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f, a1 = 0.0f, a2 = 0.0f;
    float z1 = 0.0f, z2 = 0.0f;
    bool  on = false;

    bool setup(float fc, float fs, bool hp) {
        on = false;
        z1 = z2 = 0.0f;
        if (fc <= 0.0f || fc >= kMaxFreq || fc >= 0.5f * fs) return false;
        const float w = kPi * fc / fs;
        float K;
        if (hp) {
            if (fc < kHpLinear) K = 1.0f / (kPi * fc / fs);
            else                K = 1.0f / std::tan(w);
        } else {
            if (fc < kHpLinear) K = kPi * fc / fs;
            else                K = std::tan(w);
        }
        const float inv = 1.0f / (1.0f + K + K * K);
        const float k2  = K * K;
        a1 = 2.0f * (k2 - 1.0f) * inv;
        a2 = (1.0f - K + k2) * inv;
        if (!hp) { b0 = inv; b1 = -2.0f * inv; b2 = inv; }
        else     { b0 = inv; b1 =  2.0f * inv; b2 = inv; }
        on = true;
        return true;
    }
    inline float run(float x) noexcept {
        const float y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

struct State {
    int sampleRate = 48000;

    // Параметры (в user-единицах).
    float thresholdDb = 0.0f;
    float ratio       = 4.0f;
    float attackMs    = 3.0f;
    float releaseMs   = 300.0f;
    float preCompMs   = 0.0f;
    float kneeDb      = 0.0f;
    float rmsSizeMs   = 10.0f;
    float lowpassHz   = 20000.0f;
    float hipassHz    = 0.0f;
    bool  autoMakeup  = false;
    bool  autoRelease = false;
    float legacy      = 0.25f;
    float makeupDb    = 0.0f;
    float dryDb       = -80.0f;
    float wetDb       = 0.0f;
    bool  limiter     = true;

    // Производные (пересчёт при изменении параметров).
    float thrLin = 1.0f;
    float kneeLin = 1.0f;
    float invThr = 1.0f;      // 1/T (быстрый путь в power-домене)
    float slope = 0.0f;       // 1 − 1/ratio
    float kneeTop = 1.0f;     // T·kneeLin
    float kneeInvSpan = 0.0f; // 1/(kneeTop − T) (если колено > 0)
    bool  kneeWeird = false;  // ветка A (legacy<0.25) — решается раз в refresh
    float kneeLnCap = 0.0f;   // ln(min(kneeLin, 16))
    float kneeCapM1 = 0.0f;   // kCap − 1 (ветка B)
    float thr2 = 1.0f;        // T² (порог в домене мощности — без sqrt)
    float aCoef = 0.0f;
    float rCoef = 0.0f;
    float dryLin = 0.0f;
    float wetLin = 1.0f;
    float makeupLin = 1.0f;
    int   rmsCount = 0;
    int   preSamples = 0;
    float cThr = 999.0f, cRatio = -1.0f, cAtk = -1.0f, cRel = -1.0f,
          cKnee = -1.0f, cLegacy = -2.0f, cRms = -1.0f, cPre = -1.0f, cDry = 999.0f, cWet = 999.0f,
          cLp = -1.0f, cHp = -1.0f, cMakeup = 999.0f;
    bool  valid = false;

    // Детектор.
    Biquad lp, hp;       // фильтры детектора своего сигнала (LP→HP)
    Biquad keyLp, keyHp; // те же фильтры для внешнего ключа (свой стейт)
    Ring   rmsL, rmsR;   // RMS-окна по каналам (linked max)
    Ring   preL, preR;   // pre-comp: look-ahead задержка АУДИО (L/R)

    float prevGain = 1.0f;
    float makeup   = 1.0f;
    float grDb     = 0.0f;   // текущий GR (положительный), для auto release

    // Метры.
    float meterGr  = 0.0f;
    float meterEnv = -120.0f;
    float meterIn  = -120.0f;
    float meterSc  = -120.0f;
    float meterOut = -120.0f;

    // История уровней для UI: 4 канала × 512 блоков.
    static constexpr int kHistLen = 512;
    float histIn[kHistLen]  = {0};
    float histSc[kHistLen]  = {0};
    float histGr[kHistLen]  = {0};
    float histOut[kHistLen] = {0};
    int   histPos = 0;
};

inline float dbToLin(float db) {
    return db <= -100.0f ? 0.0f : std::pow(10.0f, db * 0.05f);
}

inline void refreshDerived(State& c) {
    // Кривая: T, knee, ratio, legacy — выведённые поля считаются ЗДЕСЬ (раз в
    // смену параметров), чтобы в hot loop были только mul/add + один exp/log.
    if (!c.valid || c.thresholdDb != c.cThr || c.ratio != c.cRatio ||
        c.kneeDb != c.cKnee || c.legacy != c.cLegacy) {
        c.cThr = c.thresholdDb;
        c.cRatio = c.ratio;
        c.cKnee = c.kneeDb;
        c.cLegacy = c.legacy;
        c.thrLin = std::min(dbToLin(c.thresholdDb), kMaxThrLin);
        c.thr2 = c.thrLin * c.thrLin;
        c.invThr = c.thrLin > 1e-12f ? 1.0f / c.thrLin : 1e12f;
        c.slope = (c.ratio > 1.0f) ? (1.0f - 1.0f / c.ratio) : 0.0f;
        c.kneeLin = dbToLin(c.kneeDb);
        c.kneeTop = c.thrLin * c.kneeLin;
        c.kneeInvSpan = (c.kneeTop - c.thrLin) > 1e-12f ? 1.0f / (c.kneeTop - c.thrLin) : 0.0f;
        c.kneeWeird = std::fmod(c.legacy, 0.5f) < kKneeSwitch;
        const float kCap = std::min(c.kneeLin, kKneeCap);
        c.kneeLnCap = std::log(kCap);
        c.kneeCapM1 = kCap - 1.0f;
    }
    if (!c.valid || c.attackMs != c.cAtk) {
        c.cAtk = c.attackMs;
        const float n = c.attackMs * 0.001f * static_cast<float>(c.sampleRate);
        c.aCoef = n > 1e-9f ? std::exp(-1.0f / n) : 0.0f;
    }
    if (!c.valid || c.releaseMs != c.cRel) {
        c.cRel = c.releaseMs;
        const float n = c.releaseMs * 0.001f * static_cast<float>(c.sampleRate);
        c.rCoef = n > 1e-9f ? std::exp(-1.0f / n) : 0.0f;
    }
    if (!c.valid || c.rmsSizeMs != c.cRms) {
        c.cRms = c.rmsSizeMs;
        c.rmsCount = std::max(1, static_cast<int>(std::floor(
            c.rmsSizeMs * 0.001f * static_cast<float>(c.sampleRate))));
        c.rmsL.setActive(c.rmsCount);
        c.rmsR.setActive(c.rmsCount);
    }
    if (!c.valid || c.preCompMs != c.cPre) {
        c.cPre = c.preCompMs;
        c.preSamples = static_cast<int>(c.preCompMs * 0.001f * static_cast<float>(c.sampleRate) + 0.5f);
        c.preL.setActive(c.preSamples);
        c.preR.setActive(c.preSamples);
    }
    if (!c.valid || c.dryDb != c.cDry) {
        c.cDry = c.dryDb;
        c.dryLin = c.dryDb <= -79.5f ? 0.0f : dbToLin(c.dryDb);
    }
    if (!c.valid || c.wetDb != c.cWet) {
        c.cWet = c.wetDb;
        c.wetLin = c.wetDb <= -79.5f ? 0.0f : dbToLin(c.wetDb);
    }
    if (!c.valid || c.makeupDb != c.cMakeup) {
        c.cMakeup = c.makeupDb;
        c.makeupLin = dbToLin(c.makeupDb);
    }
    if (!c.valid || c.lowpassHz != c.cLp) {
        c.cLp = c.lowpassHz;
        const float fs = static_cast<float>(c.sampleRate);
        c.lp.setup(c.lowpassHz, fs, false);
        c.keyLp.setup(c.lowpassHz, fs, false);
    }
    if (!c.valid || c.hipassHz != c.cHp) {
        c.cHp = c.hipassHz;
        const float fs = static_cast<float>(c.sampleRate);
        c.hp.setup(c.hipassHz, fs, true);
        c.keyHp.setup(c.hipassHz, fs, true);
    }
    c.valid = true;
}

bool init(void* st, int sr) {
    auto& c = *static_cast<State*>(st);
    c.sampleRate = sr > 0 ? sr : 48000;
    const int maxRms = kMaxRmsMs * c.sampleRate / 1000 + 2;
    const int maxPre = kMaxPreMs * c.sampleRate / 1000 + 2;
    // При частичном сбое освобождаем уже выделенное (makeKernelState при
    // init()==false просто удаляет state без вызова destroy()).
    if (!c.rmsL.alloc(maxRms) || !c.rmsR.alloc(maxRms) ||
        !c.preL.alloc(maxPre) || !c.preR.alloc(maxPre)) {
        c.rmsL.release(); c.rmsR.release(); c.preL.release(); c.preR.release();
        return false;
    }
    c.prevGain = 1.0f;
    c.makeup = 1.0f;
    c.grDb = 0.0f;
    c.valid = false;
    c.ratio = 4.0f;
    refreshDerived(c);
    return true;
}

void destroy(void* st) {
    auto& c = *static_cast<State*>(st);
    c.rmsL.release(); c.rmsR.release(); c.preL.release(); c.preR.release();
}

void reset(void* st) {
    auto& c = *static_cast<State*>(st);
    c.lp.z1 = c.lp.z2 = 0.0f;
    c.hp.z1 = c.hp.z2 = 0.0f;
    c.keyLp.z1 = c.keyLp.z2 = 0.0f;
    c.keyHp.z1 = c.keyHp.z2 = 0.0f;
    c.rmsL.setActive(c.rmsL.active);
    c.rmsR.setActive(c.rmsR.active);
    c.preL.setActive(c.preL.active);
    c.preR.setActive(c.preR.active);
    c.prevGain = 1.0f; c.makeup = 1.0f; c.grDb = 0.0f;
    c.histPos = 0;
    std::memset(c.histIn, 0, sizeof c.histIn);
    std::memset(c.histSc, 0, sizeof c.histSc);
    std::memset(c.histGr, 0, sizeof c.histGr);
    std::memset(c.histOut, 0, sizeof c.histOut);
}

void set(void* st, const float* v, bool /*bypass*/) {
    auto& c = *static_cast<State*>(st);
    c.thresholdDb = std::clamp(v[kThreshold], -60.0f, 24.0f);
    c.ratio       = std::clamp(v[kRatio], 1.0f, 100.0f);
    c.attackMs    = std::clamp(v[kAttack], 0.1f, 500.0f);
    c.releaseMs   = std::clamp(v[kRelease], 1.0f, 5000.0f);
    c.preCompMs   = std::clamp(v[kPreComp], 0.0f, 250.0f);
    c.kneeDb      = std::clamp(v[kKnee], 0.0f, 24.0f);
    c.rmsSizeMs   = std::clamp(v[kRmsSize], 1.0f, 1000.0f);
    c.lowpassHz   = std::clamp(v[kLowpass], 0.0f, 20000.0f);
    c.hipassHz    = std::clamp(v[kHipass], 0.0f, 20000.0f);
    c.autoMakeup  = v[kAutoMakeup] >= 0.5f;
    c.autoRelease = v[kAutoRelease] >= 0.5f;
    c.legacy      = v[kLegacy];
    c.makeupDb    = std::clamp(v[kMakeup], 0.0f, 24.0f);
    c.dryDb       = std::clamp(v[kDry], -80.0f, 6.0f);
    c.wetDb       = std::clamp(v[kWet], -80.0f, 6.0f);
    c.limiter     = v[kLimiter] >= 0.5f;
    refreshDerived(c);
}

// RMS-окно по одному каналу: среднее x² за active сэмплов, затем sqrt.
// Пока окно не набралось (count < active) старые значения кольца не читаются:
// вычитаемое берётся только если оно уже записано после сброса (RT-безопасный
// lazy reset — смена rms_size не делает memset буфера в аудио-колбэке).
// rmsRunP возвращает МОЩНОСТЬ (среднее x²) — sqrt нужен только там, где
// действительно требуются амплитуды (колено, метры).
inline float rmsRunP(Ring& r, float x) noexcept {
    const float x2 = x * x;
    if (r.active <= 0 || !r.buf) return x2;
    const bool full = r.count >= r.active;
    r.sum += x2 - (full ? r.buf[r.pos] : 0.0f);
    r.buf[r.pos] = x2;
    if (++r.pos >= r.active) r.pos = 0;
    if (!full) ++r.count;
    const int span = full ? r.active : (r.count > 0 ? r.count : 1);
    return r.sum / static_cast<float>(span);
}

// Кривая по МОЩНОСТИ детектора P = x² (без sqrt в горячем цикле):
//   P <= T²           → 1
//   P >= (T*kneeLin)² → exp(-slope/2 · ln(P/T²)) = (T/x)^slope
//   в колене          → x = sqrt(P), обе ветки как раньше.
inline float kneeGainP(const State& c, float P) noexcept {
    if (P <= c.thr2) return 1.0f;
    const float slope = c.slope;
    if (slope <= 0.0f) return 1.0f;
    const float kTop2 = c.kneeTop * c.kneeTop;
    if (P >= kTop2) return std::exp(-0.5f * slope * std::log(P * (c.invThr * c.invThr)));
    // Колено (юдкий случай): амплитуда нужна для d = (x−T)/(kTop−T).
    const float x = std::sqrt(P);
    const float d = (x - c.thrLin) * c.kneeInvSpan;
    if (c.kneeWeird) return std::exp(-d * slope * c.kneeLnCap);      // ветка A
    return std::exp(-slope * std::log(1.0f + d * c.kneeCapM1));      // ветка B
}

void process(void* st, float* L, float* R, PFrames frames, const ScParams& sc) {
    auto& c = *static_cast<State*>(st);
    refreshDerived(c);
    const int n = static_cast<int>(frames);

    const bool useSc = sc.active && sc.buffer != nullptr;
    const bool scOff = !useSc && sc.keyOff;

    const float aCoef = c.aCoef;
    const float rCoefBase = c.rCoef;
    const float dryLin = c.dryLin, wetLin = c.wetLin;
    const bool  autoRel = c.autoRelease;
    // fast path: ratio=1 (slope=0) — curve всегда 1, GR не меняется (release → 1).
    // Всё равно ведём RMS-окна, чтобы состояние окон не разъехалось.
    const bool  noCompress = (c.slope <= 0.0f);
    // pre-comp — look-ahead: детектор видит ВХОД (без задержки), а аудио
    // (L/R) идёт через кольцо на preSamples → GR начинается раньше, чем
    // сигнал доходит до выхода. Задержка пути = preSamples (latency()).
    const bool  usePre = c.preL.active > 0 && c.preL.buf != nullptr &&
                         c.preR.buf != nullptr;

    float minG = 1.0f;
    float blockIn = 0.0f, blockSc = 0.0f, blockOut = 0.0f;
    float lastDetP = 0.0f;  // мощность детектора на последнем сэмпле (метр env)

    // ---- Блоковый fast path: сигнал детектора ниже порога ВЕСЬ блок ----
    // Условия: без сайдчейна, фильтры ДЕТЕКТОРА выключены (иначе не знаем
    // будущей картинки из-за памяти фильтра), и МОЩНОСТЬ окна после добавления
    // блока остаётся ≤ T². Тогда g=1 на весь блок: ни sqrt, ни log/exp в кривой.
    // Если g всё-таки может быть < prevGain (ранее было сжатие) — только тогда
    // идём обычным путём (там drop по release).
    bool fast = noCompress;
    if (!fast && !useSc && !c.lp.on && !c.hp.on) {
        float pk2 = 0.0f;
        for (int i = 0; i < n; ++i) {
            const float al = std::fabs(L[i]), ar = std::fabs(R[i]);
            const float pk = al > ar ? al : ar;
            const float p2 = pk * pk;
            if (p2 > pk2) pk2 = p2;
        }
        const float spanL = static_cast<float>(c.rmsL.active > 0 ? c.rmsL.active : 1);
        const float spanR = static_cast<float>(c.rmsR.active > 0 ? c.rmsR.active : 1);
        // Запас: сумма после блока ≤ sum + n*pk2 ≤ span*thr2 (для полного окна).
        const bool lowNow = (c.rmsL.sum <= spanL * c.thr2) && (c.rmsR.sum <= spanR * c.thr2);
        const bool lowBlk = (pk2 <= c.thr2) && (c.rmsL.sum + static_cast<float>(n) * pk2 <= spanL * c.thr2)
                            && (c.rmsR.sum + static_cast<float>(n) * pk2 <= spanR * c.thr2);
        // Если уже было отпущено/сжато — продолжаем обычным путём (release).
        fast = (lowNow || lowBlk) && (c.prevGain >= 1.0f - 1e-6f);
    }

    if (fast) {
        for (int i = 0; i < n; ++i) {
            const float inL = L[i], inR = R[i];
            const float al = std::fabs(inL), ar = std::fabs(inR);
            const float pk = al > ar ? al : ar;
            if (pk > blockIn) blockIn = pk;
            if (!scOff && pk > blockSc) blockSc = pk;
            // Всё равно ведём окна, чтобы состояние не разъехалось.
            lastDetP = rmsRunP(c.rmsL, inL);
            const float pr = rmsRunP(c.rmsR, inR);
            if (pr > lastDetP) lastDetP = pr;

            // release к 1 (или уже 1)
            if (c.prevGain < 1.0f) {
                const float coef = rCoefBase;
                c.prevGain = 1.0f + (c.prevGain - 1.0f) * coef;
                if (c.prevGain < minG) minG = c.prevGain;
            }
            const float mk = c.autoMakeup ? c.makeup : c.makeupLin;
            float aL = inL, aR = inR;
            if (usePre) {
                aL = c.preL.buf[c.preL.pos]; c.preL.buf[c.preL.pos] = inL;
                if (++c.preL.pos >= c.preL.active) c.preL.pos = 0;
                aR = c.preR.buf[c.preR.pos]; c.preR.buf[c.preR.pos] = inR;
                if (++c.preR.pos >= c.preR.active) c.preR.pos = 0;
            }
            const float gain = c.prevGain * mk;
            float oL = aL * gain * wetLin + aL * dryLin;
            float oR = aR * gain * wetLin + aR * dryLin;
            if (c.limiter) {
                oL = std::clamp(oL, -1.0f, 1.0f);
                oR = std::clamp(oR, -1.0f, 1.0f);
            }
            L[i] = oL; R[i] = oR;
            const float ao = std::fabs(oL) > std::fabs(oR) ? std::fabs(oL) : std::fabs(oR);
            if (ao > blockOut) blockOut = ao;
        }
        goto block_end;
    }

    for (int i = 0; i < n; ++i) {
        const float inL = L[i], inR = R[i];
        {
            const float al = std::fabs(inL), ar = std::fabs(inR);
            const float pk = al > ar ? al : ar;
            if (pk > blockIn) blockIn = pk;
        }

        // --- 1. детектор (по ВХОДУ, до pre-comp задержки аудио) ---
        // Возвращаем МОЩНОСТЬ (P = среднее x²): без sqrt в горячем цикле.
        float P;
        if (useSc) {
            float k = sc.buffer[i] * sc.keyGain;
            const float al = std::fabs(k);
            if (al > blockSc) blockSc = al;
            if (c.keyLp.on) k = c.keyLp.run(k);   // LP→HP (свой стейт у ключа)
            if (c.keyHp.on) k = c.keyHp.run(k);
            P = rmsRunP(c.rmsL, k);
        } else {
            float l = inL, r = inR;
            if (c.lp.on) { l = c.lp.run(l); r = c.lp.run(r); }
            if (c.hp.on) { l = c.hp.run(l); r = c.hp.run(r); }
            const float yl = rmsRunP(c.rmsL, l);
            const float yr = rmsRunP(c.rmsR, r);
            P = yl > yr ? yl : yr;   // linked: max по каналам
            if (!scOff) {
                const float al = std::fabs(inL), ar = std::fabs(inR);
                const float pk = al > ar ? al : ar;
                if (pk > blockSc) blockSc = pk;
            }
        }
        lastDetP = P;

        // --- 2. кривая gain (по мощности; sqrt — только в колене) ---
        const float g = noCompress ? 1.0f : kneeGainP(c, P);

        // --- 3. auto release: экспонента от GR (положительный) ---
        float rCoef = rCoefBase;
        // grDb нужен только auto release (и — из minG — метке в конце блока):
        // раньше здесь был log10 НА КАЖДЫЙ СЭМПЛ. Теперь — только если
        // autoRelease включён и есть сжатие.
        if (autoRel && c.grDb > 0.0f) {
            rCoef = std::exp((0.5f - 150.0f / c.grDb) * 0.11512925465f);
        }

        // --- 4. сглаживание attack/release ---
        const float coef = (g < c.prevGain) ? aCoef : rCoef;
        c.prevGain = g + (c.prevGain - g) * coef;
        if (autoRel)
            c.grDb = c.prevGain < 1.0f ? -20.0f * std::log10(std::max(c.prevGain, 1e-6f)) : 0.0f;

        // --- 5. auto make-up: max(prev_makeup, 1/prevGain) ---
        if (c.autoMakeup) {
            const float grLin = 1.0f / std::max(c.prevGain, 1e-9f);
            if (grLin > c.makeup) c.makeup = grLin;
        }
        const float mk = c.autoMakeup ? c.makeup : c.makeupLin;

        // --- 6. pre-comp: задержка АУДИО (look-ahead) ---
        float aL = inL, aR = inR;
        if (usePre) {
            aL = c.preL.buf[c.preL.pos]; c.preL.buf[c.preL.pos] = inL;
            if (++c.preL.pos >= c.preL.active) c.preL.pos = 0;
            aR = c.preR.buf[c.preR.pos]; c.preR.buf[c.preR.pos] = inR;
            if (++c.preR.pos >= c.preR.active) c.preR.pos = 0;
        }

        // --- 7. mix dry/wet + limiter ---
        const float gain = c.prevGain * mk;
        float oL = aL * gain * wetLin + aL * dryLin;
        float oR = aR * gain * wetLin + aR * dryLin;
        if (c.limiter) {
            oL = std::clamp(oL, -1.0f, 1.0f);
            oR = std::clamp(oR, -1.0f, 1.0f);
        }
        L[i] = oL; R[i] = oR;
        const float ao = std::fabs(oL) > std::fabs(oR) ? std::fabs(oL) : std::fabs(oR);
        if (ao > blockOut) blockOut = ao;

        if (c.prevGain < minG) minG = c.prevGain;
    }

block_end:
    c.meterGr  = minG < 1.0f ? -20.0f * std::log10(std::max(minG, 1e-6f)) : 0.0f;
    c.meterEnv = lastDetP > 1e-18f ? 10.0f * std::log10(lastDetP) : -120.0f;   // из мощности
    c.meterIn  = blockIn  > 1e-9f ? 20.0f * std::log10(blockIn)  : -120.0f;
    c.meterSc  = blockSc  > 1e-9f ? 20.0f * std::log10(blockSc)  : -120.0f;
    c.meterOut = blockOut > 1e-9f ? 20.0f * std::log10(blockOut) : -120.0f;
    const int hp = c.histPos;
    c.histIn[hp] = blockIn; c.histSc[hp] = blockSc;
    c.histGr[hp] = c.meterGr > 0.0f ? c.meterGr : 0.0f;
    c.histOut[hp] = blockOut;
    c.histPos = (hp + 1) % State::kHistLen;
}

int latency(const void* st) {
    const auto& c = *static_cast<const State*>(st);
    return c.preSamples > 0 ? c.preSamples : 0;
}

float meter(const void* st, int idx) {
    const auto& c = *static_cast<const State*>(st);
    switch (idx) {
        case kMeterGr:  return c.meterGr;
        case kMeterEnv: return c.meterEnv;
        case kMeterIn:  return c.meterIn;
        case kMeterSc:  return c.meterSc;
        case kMeterOut: return c.meterOut;
        default:        return 0.0f;
    }
}

int capture(const void* st, float* out, int max) {
    const auto& c = *static_cast<const State*>(st);
    const int N = State::kHistLen;
    const int need = N * 4;
    if (!out || max < need) return 0;
    const int pos = c.histPos;
    for (int i = 0; i < N; ++i) {
        const int k = (pos + i) % N;
        out[i]         = c.histIn[k];
        out[N + i]     = c.histSc[k];
        out[2 * N + i] = c.histGr[k];
        out[3 * N + i] = c.histOut[k];
    }
    return need;
}

const ParamDesc kParams[kNumParams] = {
    { "threshold",  -60.0f,  24.0f,   0.0f, 0, 0, "dB" },
    { "ratio",        1.0f, 100.0f,   4.0f, 0, 1, ":"  },
    { "attack",       0.1f, 500.0f,   3.0f, 0, 1, "ms" },
    { "release",      1.0f,5000.0f, 300.0f, 0, 1, "ms" },
    { "pre_comp",     0.0f, 250.0f,   0.0f, 0, 0, "ms" },
    { "knee",         0.0f,  24.0f,   0.0f, 0, 0, "dB" },
    { "rms_size",     1.0f,1000.0f,  10.0f, 0, 1, "ms" },
    { "lowpass",      0.0f,20000.0f,20000.0f, 0, 0, "Hz" },
    { "hipass",       0.0f,20000.0f,   0.0f, 0, 0, "Hz" },
    { "auto_makeup",  0.0f,   1.0f,   0.0f, 1, 0, ""   },
    { "auto_release", 0.0f,   1.0f,   0.0f, 1, 0, ""   },
    { "legacy",       0.0f,   1.0f,  0.25f, 0, 0, ""   },
    { "makeup",       0.0f,  24.0f,   0.0f, 0, 0, "dB" },
    { "dry",        -80.0f,   6.0f, -80.0f, 0, 0, "dB" },
    { "wet",        -80.0f,   6.0f,   0.0f, 0, 0, "dB" },
    { "limiter",      0.0f,   1.0f,   1.0f, 1, 0, ""   },
};

const MeterDesc kMeters[kNumMeters] = {
    { "gain_reduction",  "dB" },
    { "envelope",        "dB" },
    { "input_level",     "dB" },
    { "sidechain_level", "dB" },
    { "output_level",    "dB" },
};

void processMono(void* st, float* buf, PFrames frames, const ScParams& sc) {
    process(st, buf, buf, frames, sc);
}

const KernelDesc kDesc = {
    "rcomp",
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

const KernelDesc& rcompDesc() { return kDesc; }

} // namespace mixg::dsp
