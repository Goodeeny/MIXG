#include "dsp/EQ8.h"

#include "dsp/LspDsp.h"

#include <algorithm>
#include <cmath>
#include <new>

namespace mixg::dsp {

namespace {

using namespace eq8param;

constexpr float kPi = 3.14159265358979f;

// Дефолтные частоты полос (как в livemixer).
constexpr float kDefaultFreqs[kBands] = { 60.f, 150.f, 400.f, 1000.f, 2500.f, 5000.f, 8000.f, 12000.f };

// Безопасные тригонометрические коэффициенты.
//
// Если setCoeffs получит NaN (например, из UI при перетаскивании ручки
// пришло нечисловое значение), з-состояние biquad-а становится NaN и
// остаётся таким НАВСЕГДА — фильтр «запирается», перестаёт пропускать
// сигнал, а следующий же float-контроль (isfinite → 0) превращает
// это в пакетные нули: слышимый хрип. Защищаемся здесь, в единственном
// месте, где коэффициенты рождаются.
struct Biquad {
    float b0 = 1.f, b1 = 0.f, b2 = 0.f, a1 = 0.f, a2 = 0.f;
    alignas(16) float z1L = 0.f, z2L = 0.f, z1R = 0.f, z2R = 0.f;

    // Валидация: NaN/inf коэффициенты НЕВОССТАНОВИМО ломают z-состояние
    // (фильтр «запирается», следующий же isfinite-контроль в мастере даёт
    // пакет нулей = хрип). Если такое пришло — откатываемся в тождество.
    void sanitize() noexcept {
        const bool ok = std::isfinite(b0) && std::isfinite(b1) &&
                        std::isfinite(b2) && std::isfinite(a1) &&
                        std::isfinite(a2);
        if (!ok || std::fabs(a1) > 4.f || std::fabs(a2) > 4.f ||
            std::fabs(b0) > 64.f || std::fabs(b1) > 64.f || std::fabs(b2) > 64.f) {
            b0 = 1.f; b1 = 0.f; b2 = 0.f; a1 = 0.f; a2 = 0.f;
            z1L = z2L = z1R = z2R = 0.f;
        }
    }

    // RBJ cookbook для всех типов.
    void setCoeffs(int type, float sr, float freq, float gainDb, float q) noexcept {
        freq = std::clamp(freq, 10.f, sr * 0.49f);
        q    = std::max(q, 0.05f);
        const float A  = std::pow(10.f, gainDb / 40.f);
        const float w0 = 2.f * kPi * freq / sr;
        const float cw = std::cos(w0);
        const float sw = std::sin(w0);
        const float alpha = sw / (2.f * q);

        float bb0, bb1, bb2, aa0, aa1, aa2;
        switch (type) {
            case kTLowShelf: {
                const float sq = 2.f * std::sqrt(A) * alpha;
                aa0 = (A + 1.f) + (A - 1.f) * cw + sq;
                aa1 = -2.f * ((A - 1.f) + (A + 1.f) * cw);
                aa2 = (A + 1.f) + (A - 1.f) * cw - sq;
                bb0 = A * ((A + 1.f) - (A - 1.f) * cw + sq);
                bb1 = 2.f * A * ((A - 1.f) - (A + 1.f) * cw);
                bb2 = A * ((A + 1.f) - (A - 1.f) * cw - sq);
            } break;
            case kTHighShelf: {
                const float sq = 2.f * std::sqrt(A) * alpha;
                aa0 = (A + 1.f) - (A - 1.f) * cw + sq;
                aa1 = 2.f * ((A - 1.f) - (A + 1.f) * cw);
                aa2 = (A + 1.f) - (A - 1.f) * cw - sq;
                bb0 = A * ((A + 1.f) + (A - 1.f) * cw + sq);
                bb1 = -2.f * A * ((A - 1.f) + (A + 1.f) * cw);
                bb2 = A * ((A + 1.f) + (A - 1.f) * cw - sq);
            } break;
            case kTHighPass: {   // 2nd-order HPF
                aa0 = 1.f + alpha; aa1 = -2.f * cw; aa2 = 1.f - alpha;
                bb0 = (1.f + cw) * 0.5f; bb1 = -(1.f + cw); bb2 = bb0;
            } break;
            case kTLowPass: {    // 2nd-order LPF
                aa0 = 1.f + alpha; aa1 = -2.f * cw; aa2 = 1.f - alpha;
                bb0 = (1.f - cw) * 0.5f; bb1 = 1.f - cw; bb2 = bb0;
            } break;
            case kTNotch: {
                aa0 = 1.f + alpha; aa1 = -2.f * cw; aa2 = 1.f - alpha;
                bb0 = 1.f; bb1 = -2.f * cw; bb2 = 1.f;
            } break;
            case kTAllPass: {
                aa0 = 1.f + alpha; aa1 = -2.f * cw; aa2 = 1.f - alpha;
                bb0 = 1.f - alpha; bb1 = -2.f * cw; bb2 = 1.f + alpha;
            } break;
            case kTPeak:
            default: {           // bell
                aa0 = 1.f + alpha / A; aa1 = -2.f * cw; aa2 = 1.f - alpha / A;
                bb0 = 1.f + alpha * A; bb1 = -2.f * cw; bb2 = 1.f - alpha * A;
            } break;
        }
        const float inv = 1.f / aa0;
        b0 = bb0 * inv; b1 = bb1 * inv; b2 = bb2 * inv;
        a1 = aa1 * inv; a2 = aa2 * inv;
        sanitize();
    }

    // 1-й порядок (второй каскад для 18 dB/oct).
    void setFirstOrder(int type, float sr, float freq) noexcept {
        freq = std::clamp(freq, 10.f, sr * 0.49f);
        const float w0 = 2.f * kPi * freq / sr;
        const float cw = std::cos(w0), sw = std::sin(w0);
        const float K  = sw / (1.f + cw);        // tan(w0/2)
        const float a0 = 1.f + K;
        if (type == kTHighPass) {                // 1st-order HPF
            b0 = 1.f / a0; b1 = -1.f / a0; b2 = 0.f;
            a1 = (K - 1.f) / a0; a2 = 0.f;
        } else {                                 // 1st-order LPF
            b0 = K / a0; b1 = K / a0; b2 = 0.f;
            a1 = (K - 1.f) / a0; a2 = 0.f;
        }
        sanitize();
    }

    // Истинный band-pass (RBJ, постоянная пиковая передача).
    // Ключевое для динамической полосы: peak с gain=0 вырождается в notch и
    // НЕ изолирует полосу (вне полосы передача = 1), а band-pass изолирует.
    void setBandPass(float sr, float freq, float q) noexcept {
        freq = std::clamp(freq, 10.f, sr * 0.49f);
        q    = std::max(q, 0.05f);
        const float w0 = 2.f * kPi * freq / sr;
        const float cw = std::cos(w0);
        const float alpha = std::sin(w0) / (2.f * q);
        const float a0 = 1.f + alpha;
        b0 = alpha / a0; b1 = 0.f; b2 = -alpha / a0;
        a1 = -2.f * cw / a0; a2 = (1.f - alpha) / a0;
        sanitize();
    }

    inline float runL(float x) noexcept {
        const float y = b0 * x + z1L;
        z1L = b1 * x - a1 * y + z2L;
        z2L = b2 * x - a2 * y;
        return y;
    }
    inline float runR(float x) noexcept {
        const float y = b0 * x + z1R;
        z1R = b1 * x - a1 * y + z2R;
        z2R = b2 * x - a2 * y;
        return y;
    }
    void clearState() noexcept { z1L = z2L = z1R = z2R = 0.f; }
};

// --- Батч 8 полос ---
//
// Все biquad-ы статических полос выровнены в одинаковую структуру,
// поэтому один и тот же сэмпл идёт через 8 фильтров вертикальным
// каскадом. Между полосами (b → b+1) зависимости СОСТОЯНИЕМ нет —
// фильтры независимы — и именно это позволяет компилятору издавать
// SIMD: 8 полос × одинаковые a1/a2 = 8-wide AVX2 FMA.
//
// Итерация по сэмплам внешняя (i), по полосам внутренняя (b), поэтому
// каждый biquad видит всю последовательность сэмплов (его з-состояние
// идёт во времени ровно как у одиночного runL).
struct BandSet {
    // [band][field] — SoA, чтобы компилятор без перемешивания грузил
    // восемь коэффициентов одной FMADD-инструкцией.
    float b0[kBands], b1[kBands], b2[kBands], a1[kBands], a2[kBands];
    // Предыдущие коэффициенты: для плавного перехода (ramp) на блоке.
    float pb0[kBands], pb1[kBands], pb2[kBands], pa1[kBands], pa2[kBands];
    float z1L[kBands], z2L[kBands], z1R[kBands], z2R[kBands];
    uint8_t enabled[kBands];
    uint8_t flat[kBands];
    uint8_t ramp[kBands];    // 1 — плавно интерполировать коэф-ты на блоке

    void clear() noexcept {
        for (int b = 0; b < kBands; ++b) z1L[b] = z2L[b] = z1R[b] = z2R[b] = 0.f;
    }
};

// Векторизованный проход по 8 полосам (L-канал; R — аналогично).
// Состояние полосы читается/пишется внутри цикла по i, поэтому
// вертикальная видимость эффектов сохраняется.
inline void run8L(BandSet& s, float* x, int n) noexcept {
    // Копии в локальные массивы — компилятор держит их в регистрах.
    float b0[kBands], b1[kBands], b2[kBands], a1[kBands], a2[kBands];
    float db0[kBands], db1[kBands], db2[kBands], da1[kBands], da2[kBands];
    float z1[kBands], z2[kBands];
    const float invN = n > 0 ? 1.f / static_cast<float>(n) : 0.f;
    for (int b = 0; b < kBands; ++b) {
        b0[b] = s.b0[b]; b1[b] = s.b1[b]; b2[b] = s.b2[b];
        a1[b] = s.a1[b]; a2[b] = s.a2[b];
        z1[b] = s.z1L[b]; z2[b] = s.z2L[b];
        if (s.ramp[b]) {
            // Плавный переход: старт с прежних коэф-тов, шаг к новым за блок.
            db0[b] = (s.b0[b] - s.pb0[b]) * invN; db1[b] = (s.b1[b] - s.pb1[b]) * invN;
            db2[b] = (s.b2[b] - s.pb2[b]) * invN; da1[b] = (s.a1[b] - s.pa1[b]) * invN;
            da2[b] = (s.a2[b] - s.pa2[b]) * invN;
            b0[b] = s.pb0[b]; b1[b] = s.pb1[b]; b2[b] = s.pb2[b];
            a1[b] = s.pa1[b]; a2[b] = s.pa2[b];
        } else {
            db0[b] = db1[b] = db2[b] = da1[b] = da2[b] = 0.f;
        }
    }
    for (int i = 0; i < n; ++i) {
        float y = x[i];
        for (int b = 0; b < kBands; ++b) {
            if (!s.enabled[b]) continue;
            if (s.flat[b]) { z2[b] = z1[b]; z1[b] = y; continue; }
            const float o = b0[b] * y + z1[b];
            z1[b] = b1[b] * y - a1[b] * o + z2[b];
            z2[b] = b2[b] * y - a2[b] * o;
            y = o;
            b0[b] += db0[b]; b1[b] += db1[b]; b2[b] += db2[b];
            a1[b] += da1[b]; a2[b] += da2[b];
        }
        x[i] = y;
    }
    for (int b = 0; b < kBands; ++b) { s.z1L[b] = z1[b]; s.z2L[b] = z2[b]; }
}

inline void run8R(BandSet& s, float* x, int n) noexcept {
    float b0[kBands], b1[kBands], b2[kBands], a1[kBands], a2[kBands];
    float db0[kBands], db1[kBands], db2[kBands], da1[kBands], da2[kBands];
    float z1[kBands], z2[kBands];
    const float invN = n > 0 ? 1.f / static_cast<float>(n) : 0.f;
    for (int b = 0; b < kBands; ++b) {
        b0[b] = s.b0[b]; b1[b] = s.b1[b]; b2[b] = s.b2[b];
        a1[b] = s.a1[b]; a2[b] = s.a2[b];
        z1[b] = s.z1R[b]; z2[b] = s.z2R[b];
        if (s.ramp[b]) {
            db0[b] = (s.b0[b] - s.pb0[b]) * invN; db1[b] = (s.b1[b] - s.pb1[b]) * invN;
            db2[b] = (s.b2[b] - s.pb2[b]) * invN; da1[b] = (s.a1[b] - s.pa1[b]) * invN;
            da2[b] = (s.a2[b] - s.pa2[b]) * invN;
            b0[b] = s.pb0[b]; b1[b] = s.pb1[b]; b2[b] = s.pb2[b];
            a1[b] = s.pa1[b]; a2[b] = s.pa2[b];
        } else { db0[b] = db1[b] = db2[b] = da1[b] = da2[b] = 0.f; }
    }
    for (int i = 0; i < n; ++i) {
        float y = x[i];
        for (int b = 0; b < kBands; ++b) {
            if (!s.enabled[b]) continue;
            if (s.flat[b]) { z2[b] = z1[b]; z1[b] = y; continue; }
            const float o = b0[b] * y + z1[b];
            z1[b] = b1[b] * y - a1[b] * o + z2[b];
            z2[b] = b2[b] * y - a2[b] * o;
            y = o;
            b0[b] += db0[b]; b1[b] += db1[b]; b2[b] += db2[b];
            a1[b] += da1[b]; a2[b] += da2[b];
        }
        x[i] = y;
    }
    for (int b = 0; b < kBands; ++b) { s.z1R[b] = z1[b]; s.z2R[b] = z2[b]; }
}

// Моно-прод: один буфер через 8 полос (L-состояние).
inline void run8Mono(BandSet& s, float* x, int n) noexcept {
    float b0[kBands], b1[kBands], b2[kBands], a1[kBands], a2[kBands];
    float db0[kBands], db1[kBands], db2[kBands], da1[kBands], da2[kBands];
    float z1[kBands], z2[kBands];
    const float invN = n > 0 ? 1.f / static_cast<float>(n) : 0.f;
    for (int b = 0; b < kBands; ++b) {
        b0[b] = s.b0[b]; b1[b] = s.b1[b]; b2[b] = s.b2[b];
        a1[b] = s.a1[b]; a2[b] = s.a2[b];
        z1[b] = s.z1L[b]; z2[b] = s.z2L[b];
        if (s.ramp[b]) {
            db0[b] = (s.b0[b] - s.pb0[b]) * invN; db1[b] = (s.b1[b] - s.pb1[b]) * invN;
            db2[b] = (s.b2[b] - s.pb2[b]) * invN; da1[b] = (s.a1[b] - s.pa1[b]) * invN;
            da2[b] = (s.a2[b] - s.pa2[b]) * invN;
            b0[b] = s.pb0[b]; b1[b] = s.pb1[b]; b2[b] = s.pb2[b];
            a1[b] = s.pa1[b]; a2[b] = s.pa2[b];
        } else { db0[b] = db1[b] = db2[b] = da1[b] = da2[b] = 0.f; }
    }
    for (int i = 0; i < n; ++i) {
        float y = x[i];
        for (int b = 0; b < kBands; ++b) {
            if (!s.enabled[b]) continue;
            if (s.flat[b]) { z2[b] = z1[b]; z1[b] = y; continue; }
            const float o = b0[b] * y + z1[b];
            z1[b] = b1[b] * y - a1[b] * o + z2[b];
            z2[b] = b2[b] * y - a2[b] * o;
            y = o;
            b0[b] += db0[b]; b1[b] += db1[b]; b2[b] += db2[b];
            a1[b] += da1[b]; a2[b] += da2[b];
        }
        x[i] = y;
    }
    for (int b = 0; b < kBands; ++b) { s.z1L[b] = z1[b]; s.z2L[b] = z2[b]; }
}

// Рампированные коэффициенты для одиночного биквада (доп. каскады кат-фильтров):
// при смене частоты/добротности кат-полосы коэффициенты переходят плавно за
// блок, а не ступенькой (ступенька z-состояния → «бульканье»/щелчок).
struct BiquadRamp {
    float b0, b1, b2, a1, a2;
    // kick: стартуют с текущих коэф-тов биквада и за n сэмплов доходят до цели.
    void begin(const Biquad& q, int n) noexcept {
        b0 = q.b0; b1 = q.b1; b2 = q.b2; a1 = q.a1; a2 = q.a2;
        db0 = (q.b0 - b0) / static_cast<float>(n > 0 ? n : 1);
        db1 = (q.b1 - b1) / static_cast<float>(n > 0 ? n : 1);
        db2 = (q.b2 - b2) / static_cast<float>(n > 0 ? n : 1);
        da1 = (q.a1 - a1) / static_cast<float>(n > 0 ? n : 1);
        da2 = (q.a2 - a2) / static_cast<float>(n > 0 ? n : 1);
    }
    float db0, db1, db2, da1, da2;
};

// Один канал с интерполяцией коэффициентов (Direct Form II transposed).
inline void runRamp(BiquadRamp& r, Biquad& q, bool right, float* x, int n) noexcept {
    float b0 = r.b0, b1 = r.b1, b2 = r.b2, a1 = r.a1, a2 = r.a2;
    const float db0 = r.db0, db1 = r.db1, db2 = r.db2, da1 = r.da1, da2 = r.da2;
    float z1 = right ? q.z1R : q.z1L, z2 = right ? q.z2R : q.z2L;
    for (int i = 0; i < n; ++i) {
        const float y = x[i];
        const float o = b0 * y + z1;
        z1 = b1 * y - a1 * o + z2;
        z2 = b2 * y - a2 * o;
        x[i] = o;
        b0 += db0; b1 += db1; b2 += db2; a1 += da1; a2 += da2;
    }
    q.b0 = b0; q.b1 = b1; q.b2 = b2; q.a1 = a1; q.a2 = a2;
    if (right) { q.z1R = z1; q.z2R = z2; } else { q.z1L = z1; q.z2L = z2; }
}

struct State {
    int sampleRate = 48000;
    static constexpr int kLspFadeLen = 256;   // ~5 мс при 48 кГц — сглаживание reconfig LSP
    int lspFadeLeft = 0;

    // --- 8 статических полос ---
    float   freq[kBands];
    float   gain[kBands];
    float   q[kBands];
    uint8_t type[kBands];
    uint8_t enabled[kBands];
    uint8_t order[kBands];

    Biquad  band[kBands];
    Biquad  cutExtra[kBands];    // доп. каскад HP/LP: 18 (1-й пор.) / 24 (Q=0.5412) / 36 (Q=0.5176)
    Biquad  cutExtra2[kBands];   // третий каскад для 36 dB/oct (Q=1.9319)

    // Батч 8 полос для быстрого пути (SoA + вертикальный проход).
    // Коэффициенты зеркалятся из band[b] в refreshCoeffs(); процесс идёт
    // через run8L/run8R, НЕ через одиночные Biquad::runL.
    //
    // Батч 8 полос для быстрого пути (SoA + вертикальный проход).
    // Коэффициенты зеркалятся из band[b] в refreshCoeffs(); процесс идёт
    // через run8L/run8R, НЕ через одиночные Biquad::runL.
    BandSet bp;

    // Плавный GAIN: счётчик блоков, в течение которых выход полосы
    // поднимается до полного (включение с нуля / смена типа сбрасывает
    // z-состояние). Прямая интерполяция коэффициентов biquad-ов —
    // некорректна и слышна хрипом, поэтому её нет. См. process().
    uint8_t warmUp[kBands];

    // LSP-путь для 8 статических полос (если библиотека собрана).
    // Если nullptr — используется наш каскад выше.
    lsp::Peq8* peq = nullptr;
    bool      peqStructural = false;   // структурная смена каскада LSP (нужен fade)
    // Флаги «коэффициенты доп. каскада кат-полосы изменились — рамить на блоке».
    uint8_t   cutExtraRamp[kBands]{};
    uint8_t   cutExtra2Ramp[kBands]{};
    int        peqSR = 0;

    // кэш применённых значений
    float   appliedFreq[kBands];
    float   appliedGain[kBands];
    float   appliedQ[kBands];
    uint8_t appliedType[kBands];
    uint8_t appliedOrder[kBands];
    bool    flat[kBands];        // полоса = тождество (пропускаем)
    uint8_t resetFlag[kBands];   // запрос сброса z-состояния
    bool    coeffsValid;

    // --- динамическая полоса ---
    float   dFreq, dGain, dQ;
    uint8_t dEnabled;
    float   dThr, dRatio, dAtk, dRel, dRange, dHold;
    uint8_t dMode;
    uint8_t dType;      // kDBell / kDShelfLow / … (только LSP-путь)


    Biquad  dynBand;
    float   dynEnv;
    float   dynHoldMs;
    float   dynGrDb;
    float   dynAtkCoef, dynRelCoef;
    float   dynAppliedAtk, dynAppliedRel;
    bool    dynCoeffsValid;
    float   appliedDFreq, appliedDGain, appliedDQ;

    // LSP-путь динамической полосы (Sidechain+Compressor+DynamicFilters).
    // Если nullptr — наша скалярная реализация ниже. Включается только
    // при dEnabled != 0 (без динамики LSP-полоса просто тратила бы CPU).
    lsp::DynBand* dynLsp = nullptr;
    int           dynLspSR = 0;
    float         dynLspAppliedThr, dynLspAppliedRatio, dynLspAppliedRange;
    float         dynLspAppliedAtk, dynLspAppliedRel, dynLspAppliedQ;
    float         dynLspAppliedFreq, dynLspAppliedGain;
    uint8_t       dynLspAppliedType;
    bool          dynLspValid;

    // sidechain key-фильтр
    float   kfB0, kfB1, kfB2, kfA1, kfA2;
    float   kfZ1, kfZ2;
    float   kfPrevFreq, kfPrevQ;
    int     kfPrevMode;
};

// Есть ли включённая полоса HP/LP (кат)? Для них крутизна (порядок 12/18/24/36
// dB/oct) реализована нашим каскадом биквадов (band + cutExtra + cutExtra2).
// LSP-Equalizer порядок кат-фильтров параметром order не понимает (у него
// крутизна BWC-кат задаётся «слайсом» из fGain — для HP/LP это была
// несогласованная кривая). При наличии кат-полосы идём скалярным батч-путём:
// те же коэффициенты/порядок, что рисует UI-кривая АЧХ.
// Крутизна HP/LP по order: 0 = 12 dB/oct (только band, Q=0.7071),
// 1 = 24 dB/oct (+ cutExtra Q=0.5412, каскад 4-го порядка),
// 2 = 36 dB/oct (+ cutExtra Q=0.5176 и cutExtra2 Q=1.9319, 6-й порядок).
inline bool cutNeedsExtra(uint8_t ord) noexcept { return ord == 1 || ord >= 2; }
inline bool cutNeedsExtra2(uint8_t ord) noexcept { return ord >= 2; }

inline bool hasEnabledCut(const State& e) noexcept {
    for (int b = 0; b < kBands; ++b) {
        if (!e.enabled[b]) continue;
        const uint8_t t = e.type[b];
        if (t == kTHighPass || t == kTLowPass) return true;
    }
    return false;
}

inline void cutClearAllStates(Biquad& bq) noexcept {
    bq.z1L = bq.z2L = bq.z1R = bq.z2R = 0.f;
}

// Доп. каскады кат-фильтров (cutExtra/cutExtra2): коэффициенты НЕ рамим
// (их два на полосу и они разной природы), только сбрасываем состояние при
// смене порядка. При обновлении коэффициентов плавность даёт небольшой
// кроссфейд в process (см. gCutFade в State::cutFade).
inline void refreshCoeffs(State& e) noexcept {
    const float sr = static_cast<float>(e.sampleRate);

    for (int b = 0; b < kBands; ++b) {
        const float   f   = e.freq[b];
        const float   g   = e.gain[b];
        const float   q   = e.q[b];
        const uint8_t t   = e.type[b];
        const uint8_t ord = e.order[b];
        const bool same = e.appliedFreq[b] == f && e.appliedGain[b] == g &&
                          e.appliedQ[b] == q && e.appliedType[b] == t &&
                          e.appliedOrder[b] == ord;
        // Смена порядка кат-фильтра (при неизменных freq/q) тоже меняет
        // коэффициенты доп. каскадов — её нельзя пропускать как «same».
        const bool orderChanged = e.coeffsValid && e.appliedType[b] == t &&
                                  e.appliedOrder[b] != ord;
        if (same && e.coeffsValid) { e.bp.ramp[b] = 0; continue; }

        e.band[b].setCoeffs(t, sr, f, g, q);
        // ЩЁЛЧОК ЧЕРЕЗ НОЛЬ: раньше peak/shelf при gain≈0 помечались flat и
        // полоса ПРОПУСКАЛАСЬ. При переходе gain через 0 линия то включалась,
        // то выключалась — z-состояние биквада прыгало → щелчок.
        // Теперь полоса ВСЕГДА считается биквадом (при gain=0 он тождественный,
        // z-состояние непрерывно), а flat — только для реально отключённых.
        e.flat[b] = !e.enabled[b];
        if (t == kTHighPass || t == kTLowPass) {
            if (ord == 1) {
                // 24 dB/oct: 4-й порядок (Butterworth) — 2 пары полюсов.
                e.cutExtra[b].setCoeffs(t, sr, f, g, 0.5412f);
                if (orderChanged) cutClearAllStates(e.cutExtra[b]);
                else if (e.coeffsValid) e.cutExtraRamp[b] = 1;
            } else if (ord >= 2) {
                // 36 dB/oct: 6-й порядок (Butterworth) — 3 пары полюсов:
                // базовая полоса (Q=0.7071) + Q=0.5176 + Q=1.9319.
                e.cutExtra[b].setCoeffs(t, sr, f, g, 0.5176f);
                e.cutExtra2[b].setCoeffs(t, sr, f, g, 1.9319f);
                if (orderChanged) { cutClearAllStates(e.cutExtra[b]); cutClearAllStates(e.cutExtra2[b]); }
                else if (e.coeffsValid) { e.cutExtraRamp[b] = 1; e.cutExtra2Ramp[b] = 1; }
            } else if (orderChanged) {
                // Вернулись на 12 dB/oct — старые каскады не должны «звенеть».
                cutClearAllStates(e.cutExtra[b]);
                cutClearAllStates(e.cutExtra2[b]);
            }
        }
        // Зеркало в батч-структуру для быстрого пути.
        const Biquad& bq = e.band[b];
        // Плавный переход коэф-тов на блоке (без щелчка при движении ручки).
        // Не рамим при смене типа/включении/сбросе — там z-состояние всё равно
        // обнуляется (тогда мгновенно, warmUp подводит уровень).
        const bool typeOrEnableChange =
            e.appliedType[b] != t || e.appliedOrder[b] != ord;
        const bool firstTime = !e.coeffsValid;
        if (!firstTime && !typeOrEnableChange && !e.resetFlag[b]) {
            e.bp.pb0[b] = e.bp.b0[b]; e.bp.pb1[b] = e.bp.b1[b]; e.bp.pb2[b] = e.bp.b2[b];
            e.bp.pa1[b] = e.bp.a1[b]; e.bp.pa2[b] = e.bp.a2[b];
            e.bp.ramp[b] = 1;
        } else {
            e.bp.pb0[b] = bq.b0; e.bp.pb1[b] = bq.b1; e.bp.pb2[b] = bq.b2;
            e.bp.pa1[b] = bq.a1; e.bp.pa2[b] = bq.a2;
            e.bp.ramp[b] = 0;
        }
        e.bp.b0[b] = bq.b0; e.bp.b1[b] = bq.b1; e.bp.b2[b] = bq.b2;
        e.bp.a1[b] = bq.a1; e.bp.a2[b] = bq.a2;
        e.bp.enabled[b] = e.enabled[b];
        e.bp.flat[b]    = e.flat[b] ? 1 : 0;
        if (e.resetFlag[b]) { e.bp.z1L[b] = e.bp.z2L[b] = e.bp.z1R[b] = e.bp.z2R[b] = 0.f; }

        // Warm-up: при включении с нуля / переключении типа z-состояние
        // сброшено — блок начинался бы с пустого фильтра и давал «провал».
        // Поднимаем новую полосу за ~4 блока вместо ступеньки/тишины.
        // Это НЕ интерполяция коэффициентов (она и рождала хрип), а только
        // плавный подвод большого шага: 0 → +12 дБ внутри 40 мс.
        if (e.resetFlag[b] && e.enabled[b]) e.warmUp[b] = 4;
        else if (!e.enabled[b])             e.warmUp[b] = 0;

        e.appliedFreq[b] = f;  e.appliedGain[b] = g;
        e.appliedQ[b] = q;     e.appliedType[b] = t;
        e.appliedOrder[b] = ord;

    }
    e.coeffsValid = true;

    const float df = e.dFreq, dg = e.dGain, dq = e.dQ;
    if (!e.dynCoeffsValid || df != e.appliedDFreq || dg != e.appliedDGain || dq != e.appliedDQ) {
        // Полоса ВСЕГДА считается как band-pass (чистая изоляция полосы).
        // Усиление применяется снаружи как band*(10^(g/20)-1) — иначе двойной учёт.
        e.dynBand.setBandPass(sr, df, dq);
        e.appliedDFreq = df; e.appliedDGain = dg; e.appliedDQ = dq;
        e.dynCoeffsValid = true;
    }
    if (e.dAtk != e.dynAppliedAtk) {
        e.dynAppliedAtk = e.dAtk;
        e.dynAtkCoef = std::exp(-1.f / std::max(0.1f, e.dAtk * 0.001f * sr));
    }
    if (e.dRel != e.dynAppliedRel) {
        e.dynAppliedRel = e.dRel;
        e.dynRelCoef = std::exp(-1.f / std::max(1.0f, e.dRel * 0.001f * sr));
    }
}

inline void updateKeyFilter(State& e, const ScParams& sc) noexcept {
    if (sc.keyMode == 0) {
        e.kfB0 = 1.f; e.kfB1 = e.kfB2 = e.kfA1 = e.kfA2 = 0.f;
        e.kfPrevMode = 0;
        return;
    }
    if (sc.keyFreq == e.kfPrevFreq && sc.keyQ == e.kfPrevQ && sc.keyMode == e.kfPrevMode) return;
    e.kfPrevFreq = sc.keyFreq; e.kfPrevQ = sc.keyQ; e.kfPrevMode = sc.keyMode;

    const float sr = static_cast<float>(e.sampleRate);
    const float w0 = 2.f * kPi * sc.keyFreq / sr;
    const float alpha = std::sin(w0) / (2.f * sc.keyQ);
    const float cw = std::cos(w0);
    float b0 = 1.f, b1 = 0.f, b2 = 0.f;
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
    e.kfB0 = b0 / a0; e.kfB1 = b1 / a0; e.kfB2 = b2 / a0;
    e.kfA1 = a1 / a0; e.kfA2 = a2 / a0;
}

// --- Контракт ядра ---

bool init(void* st, int sr) {
    auto& e = *static_cast<State*>(st);
    e.sampleRate = sr > 0 ? sr : 48000;
    for (int i = 0; i < kBands; ++i) {
        e.freq[i]    = kDefaultFreqs[i];
        e.gain[i]    = 0.f;
        e.q[i]       = 0.7f;
        e.type[i]    = kTPeak;
        e.enabled[i] = 1;
        e.order[i]   = 0;
        e.appliedFreq[i] = -1.f; // принудить пересчёт
        e.flat[i] = false;
        e.resetFlag[i] = 0;
        e.warmUp[i]    = 0;
        e.band[i].clearState();
        e.cutExtra[i].clearState();
        e.cutExtra2[i].clearState();
    }
    e.bp.clear();
    e.coeffsValid = false;

    e.dFreq = 2000.f; e.dGain = 0.f; e.dQ = 1.f; e.dEnabled = 0;
    e.dThr = -30.f; e.dRatio = 4.f; e.dAtk = 10.f; e.dRel = 100.f;
    e.dRange = 12.f; e.dMode = 0; e.dHold = 30.f; e.dType = kDBell;
    e.dynBand.clearState();
    e.dynEnv = 0.f; e.dynGrDb = 0.f;
    e.dynAppliedAtk = e.dynAppliedRel = -1.f;
    e.dynHoldMs = 0.f;
    e.dynCoeffsValid = false;
    e.appliedDFreq = -1.f;

    e.dynLsp = nullptr; e.dynLspSR = 0; e.dynLspValid = false;
    e.dynLspAppliedThr = e.dynLspAppliedRatio = e.dynLspAppliedRange = -999.f;
    e.dynLspAppliedAtk = e.dynLspAppliedRel = e.dynLspAppliedQ = -999.f;
    e.dynLspAppliedFreq = e.dynLspAppliedGain = -999.f;
    e.dynLspAppliedType = 255;

    // LSP-динамическую полосу создаём ЗДЕСЬ, в init() (control-поток).
    // Раньше это делал process() при первом включении динамики — а это
    // аллокация и три конструктора LSP в RT-потоке. На стенде давало
    // пик 355 us вместо 72 us; на живом звуке — слышимый скрип.
    if (lsp::available()) {
        auto* db = new (std::nothrow) lsp::DynBand();
        if (db && db->init(e.sampleRate, kMaxBlock, 3 /*FLT_BT_RLC_BELL*/)) {
            e.dynLsp   = db;
            e.dynLspSR = e.sampleRate;
        } else {
            delete db;
        }
    }

    e.kfB0 = 1.f; e.kfB1 = e.kfB2 = e.kfA1 = e.kfA2 = 0.f;
    e.kfZ1 = e.kfZ2 = 0.f;
    e.kfPrevFreq = -1.f; e.kfPrevQ = -1.f; e.kfPrevMode = -1;

    // LSP-путь: 8 статических полос. Если библиотека недоступна — nullptr,
    // и работаем на своих биквадах (функциональность идентична).
    e.peq   = nullptr;
    e.peqSR = 0;
    if (lsp::available()) {
        auto* peq = new (std::nothrow) lsp::Peq8();
        if (peq && peq->init(e.sampleRate)) {
            e.peq   = peq;
            e.peqSR = e.sampleRate;
        } else {
            delete peq;
        }
    }

    refreshCoeffs(e);
    return true;
}

void destroy(void* st) {
    auto& e = *static_cast<State*>(st);
    if (e.peq) { e.peq->destroy(); delete e.peq; e.peq = nullptr; }
    if (e.dynLsp) { e.dynLsp->destroy(); delete e.dynLsp; e.dynLsp = nullptr; }
}

void reset(void* st) {
    auto& e = *static_cast<State*>(st);
    for (int i = 0; i < kBands; ++i) { e.band[i].clearState(); e.cutExtra[i].clearState(); e.cutExtra2[i].clearState(); e.warmUp[i] = 0; }
    e.bp.clear();
    e.dynBand.clearState();
    e.dynEnv = 0.f; e.dynGrDb = 0.f; e.dynHoldMs = 0.f;
    e.kfZ1 = e.kfZ2 = 0.f;
}

void set(void* st, const float* v, bool /*bypass*/) {
    auto& e = *static_cast<State*>(st);
    // Параметры старых сессий/пресетов могли выходить за новые пределы
    // (gain ±36 → ±24, order 3 → 2): set() клампит локально; саму модель
    // чистит миграция при загрузке (SessionStore::slotFromJson).

    for (int b = 0; b < kBands; ++b) {
        const float* p = v + b * kStride;
        const float nf = std::clamp(p[kFreq], 10.f, 20000.f);
        const float ng = std::clamp(p[kGain], -kGainMaxDb, kGainMaxDb);
        const float nq = std::clamp(p[kQ], 0.05f, 20.f);
        const uint8_t nt = static_cast<uint8_t>(std::clamp<int>(static_cast<int>(p[kType] + 0.5f), 0, 6));
        const uint8_t ne = p[kEnabled] >= 0.5f ? 1 : 0;
        // order: 0=12, 1=24, 2=36 dB/oct. Старые сессии могли сохранить 3
        // (прежняя шкала 0..3 с 18-dB) — клампим в 2, чтобы модель не хранила
        // значение вне диапазона ParamDesc (UI select его не покажет).
        const float rawOrd = p[kOrder];
        const uint8_t no = static_cast<uint8_t>(std::clamp<int>(
            static_cast<int>(std::lround(std::clamp(rawOrd, 0.f, 2.f))), 0, 2));

        if (nt != e.type[b] || no != e.order[b]) e.resetFlag[b] = 1;
        if (ne && !e.enabled[b])                 e.resetFlag[b] = 1;
        if (nt != e.type[b] || ne != e.enabled[b] ||
            ((nt == kTHighPass || nt == kTLowPass) && no != e.order[b]))
            e.peqStructural = true;
        e.freq[b] = nf; e.gain[b] = ng; e.q[b] = nq;
        e.type[b] = nt; e.enabled[b] = ne; e.order[b] = no;

        // LSP-путь: выключенная полоса — это flat (тип NONE), чтобы не
        // накапливать лишние каскады. Для HP/LP порядок (крутизна 12/24/36)
        // передаётся через fGain (см. LspDsp.cpp slopeForCut).
        if (e.peq) {
            const bool isCut = (nt == kTHighPass || nt == kTLowPass);
            const float lspGain = isCut ? static_cast<float>(no) : ng;
            if (!ne) e.peq->setBand(b, /*выкл.*/ -1, 1000.f, 0.f, 0.7f);
            else     e.peq->setBand(b, nt, nf, lspGain, nq);
        }
    }

    // Заранее перестраиваем каскады LSP ЗДЕСЬ (control-поток).
    // Иначе Equalizer::process() сделает это внутри RT-блока, и фильтр
    // с памятью «прыгнет» на новых коэффициентах → щелчок при движении GAIN.
    if (e.peq) {
        const bool structural = e.peqStructural;
        e.peq->applyPending();
        e.peqStructural = false;
        if (structural) e.lspFadeLeft = State::kLspFadeLen;
    }

    const float* d = v + kDynBase;
    e.dFreq    = std::clamp(d[kDFreq], 20.f, 20000.f);
    e.dGain    = std::clamp(d[kDGain], -kGainMaxDb, kGainMaxDb);
    e.dQ       = std::clamp(d[kDQ], 0.1f, 20.f);
    e.dEnabled = d[kDEnabled] >= 0.5f ? 1 : 0;
    e.dThr     = std::clamp(d[kDThr], -80.f, 0.f);
    e.dRatio   = std::clamp(d[kDRatio], 0.25f, 20.f);
    e.dAtk     = std::clamp(d[kDAtk], 0.1f, 200.f);
    e.dRel     = std::clamp(d[kDRel], 5.f, 2000.f);
    e.dRange   = std::clamp(d[kDRange], 0.f, 36.f);
    e.dMode    = d[kDMode] >= 0.5f ? 1 : 0;
    e.dHold    = std::clamp(d[kDHold], 0.f, 1000.f);
    e.dType    = static_cast<uint8_t>(std::clamp<int>(
                     static_cast<int>(d[kDType] + 0.5f), 0, 5));

    refreshCoeffs(e);

    // LSP-динамика: применяем параметры ЗДЕСЬ (control-поток при set()).
    // setType/setBand/setDynamics пересчитывают каскады LSP — в RT-цикле
    // это даёт скачки времени блока (слышно как скрип).
    if (e.dynLsp) {
        auto* db = e.dynLsp;
        if (e.dType != e.dynLspAppliedType) {
            db->setType(static_cast<uint32_t>(lsp::dynLspType(e.dType)));
            e.dynLspAppliedType = e.dType;
        }
        if (e.dFreq != e.dynLspAppliedFreq ||
            e.dGain != e.dynLspAppliedGain ||
            e.dQ    != e.dynLspAppliedQ) {
            db->setBand(e.dFreq, e.dGain, e.dQ);
            e.dynLspAppliedFreq = e.dFreq;
            e.dynLspAppliedGain = e.dGain;
            e.dynLspAppliedQ    = e.dQ;
        }
        if (e.dThr   != e.dynLspAppliedThr   ||
            e.dRatio != e.dynLspAppliedRatio ||
            e.dRange != e.dynLspAppliedRange ||
            e.dAtk   != e.dynLspAppliedAtk   ||
            e.dRel   != e.dynLspAppliedRel) {
            db->setDynamics(e.dThr, e.dRatio, e.dAtk, e.dRel,
                            0.0f /*knee*/, e.dRange, e.dHold);
            e.dynLspAppliedThr   = e.dThr;
            e.dynLspAppliedRatio = e.dRatio;
            e.dynLspAppliedRange = e.dRange;
            e.dynLspAppliedAtk   = e.dAtk;
            e.dynLspAppliedRel   = e.dRel;
        }
    }
}

void process(void* st, float* L, float* R, PFrames frames, const ScParams& sc) {
    auto& e = *static_cast<State*>(st);
    refreshCoeffs(e);
    const int n = static_cast<int>(frames);

    // --- 8 статических полос ---
    // Если доступен LSP (dspu::Equalizer IIR), весь каскад делает он:
    // на 8 полосах это в ~6 раз быстрее нашего скалярного цикла.
    // Кат-полосы (HP/LP) — на нашем скалярном пути: LSP не знает наш order.
    if (e.peq && !hasEnabledCut(e)) {
        // Сбросы полос отрабатывает LSP при смене параметров (setBand),
        // промежуточное z-состояние сбрасываем только по явному запросу.
        for (int b = 0; b < kBands; ++b) {
            if (e.resetFlag[b]) { e.resetFlag[b] = 0; }
        }
        e.peq->process(L, R, n);
        // LSP-путь мог только что перестроить каскад при смене структуры —
        // плавно подводим выход, чтобы не щёлкнуть.
        if (e.lspFadeLeft > 0) {
            const float g0 = 1.f - static_cast<float>(e.lspFadeLeft) / static_cast<float>(State::kLspFadeLen);
            for (int i = 0; i < n; ++i) {
                const float g = g0 + (1.f - g0) * (static_cast<float>(i + 1) / static_cast<float>(n));
                L[i] *= g; R[i] *= g;
            }
            e.lspFadeLeft -= n;
            if (e.lspFadeLeft < 0) e.lspFadeLeft = 0;
        }
    } else {
    if (e.lspFadeLeft) e.lspFadeLeft = 0;
    // Батч-путь: полосы идут вертикально, по сэмплу через все 8.
    // Экстра-каскады HP/LP (18/24/36 dB/oct) применяем после, отдельно.
    for (int b = 0; b < kBands; ++b) {
        if (e.resetFlag[b]) { e.resetFlag[b] = 0; }
    }
    run8L(e.bp, L, n);
    run8R(e.bp, R, n);

    // Warm-up полос: k = убывающая доля текущего выходного сигнала.
    // За 4 блока 0 → полный выход — без щелчка на включении.
    for (int b = 0; b < kBands; ++b) {
        if (e.warmUp[b] == 0) continue;
        const float k = 0.25f * static_cast<float>(5 - e.warmUp[b]);   // 0.25..1.0
        for (int i = 0; i < n; ++i) { L[i] *= k; R[i] *= k; }
        --e.warmUp[b];
    }

    bool extra = false, extra2 = false;
    for (int b = 0; b < kBands; ++b) {
        if (!e.enabled[b]) continue;
        const uint8_t t = e.type[b];
        if (cutNeedsExtra(e.order[b]) && (t == kTHighPass || t == kTLowPass)) {
            extra = true;
            if (cutNeedsExtra2(e.order[b])) extra2 = true;
        }
    }
    if (extra) {
        for (int b = 0; b < kBands; ++b) {
            if (!e.enabled[b]) continue;
            const uint8_t t = e.type[b];
            if (!(cutNeedsExtra(e.order[b]) && (t == kTHighPass || t == kTLowPass))) continue;
            Biquad& bx = e.cutExtra[b];
            if (e.cutExtraRamp[b]) {
                e.cutExtraRamp[b] = 0;
                BiquadRamp r{}; r.begin(bx, n);
                runRamp(r, bx, false, L, n);
                r.begin(bx, n);        // второй канал — от уже дошёдших коэф-тов к цели (без шага)
                runRamp(r, bx, true, R, n);
            } else {
                for (int i = 0; i < n; ++i) {
                    L[i] = bx.runL(L[i]);
                    R[i] = bx.runR(R[i]);
                }
            }
        }
    }
    if (extra2) {
        for (int b = 0; b < kBands; ++b) {
            if (!e.enabled[b]) continue;
            const uint8_t t = e.type[b];
            if (!(cutNeedsExtra2(e.order[b]) && (t == kTHighPass || t == kTLowPass))) continue;
            Biquad& bx = e.cutExtra2[b];
            if (e.cutExtra2Ramp[b]) {
                e.cutExtra2Ramp[b] = 0;
                BiquadRamp r{}; r.begin(bx, n);
                runRamp(r, bx, false, L, n);
                r.begin(bx, n);
                runRamp(r, bx, true, R, n);
            } else {
                for (int i = 0; i < n; ++i) {
                    L[i] = bx.runL(L[i]);
                    R[i] = bx.runR(R[i]);
                }
            }
        }
    }
    } // конец ветки «свои биквады»

    // --- 9-я: динамическая полоса (параллельный band-gain) ---
    const float dGainDb  = e.dGain;
    const float range    = e.dRange;
    const float ratio    = e.dRatio;
    const float slope    = (ratio > 1.f) ? (1.f - 1.f / ratio) : 0.f;
    const bool  dynOn    = e.dEnabled != 0;
    // Ключ OFF (ScParams::keyOff): детектор не используется — динамика не
    // срабатывает, полоса работает только статически (gain).
    const bool  dynActive = dynOn && range > 1e-3f && !sc.keyOff;
    const float gStatic  = std::pow(10.f, dGainDb / 20.f) - 1.f;

    // --- LSP-путь динамической полосы ---
    //
    // dynLsp реализует динамику как компрессор на выходе полосы-фильтра
    // (Sidechain → Compressor → DynamicFilters). Семантически это та же
    // задача, что и наш band-gain: огибающая ключа двигает усиление полосы.
    //
    // Включаем только при dynOn: без динамики LSP-цепочка (три объекта +
    // четыре буфера) не нужна — статический сдвиг считаем сами.
    // Динамическая полоса — СКАЛЯРНЫЙ путь (ниже).
    //
    // LSP-путь (DynBand: Sidechain→Compressor→DynamicFilters) выключен:
    // на низких частотах он давал нестабильное усиление полосы (выход
    // «гулял» ×0.89…×1.41 при неизменном входе) и слышимый хрип.
    // Скалярный путь проверен: стабилен, предсказуем, не зависит от
    // пересчёта каскадов LSP на каждый сэмпл.
    (void)dynOn;

    if (!dynActive) {
        // Без динамики и без статического усиления вклад полосы = 0.
        if (std::fabs(gStatic) < 1e-6f) {
            e.dynGrDb = 0.f;
            return;
        }
        for (int i = 0; i < n; ++i) {
            const float xL = L[i], xR = R[i];
            const float bL = e.dynBand.runL(xL);   // изолированная полоса
            const float bR = e.dynBand.runR(xR);
            L[i] = xL + bL * gStatic;
            R[i] = xR + bR * gStatic;
        }
        e.dynGrDb = 0.f;
        return;
    }

    const float thresh  = e.dThr;
    const bool  useSc   = sc.active && sc.buffer != nullptr;
    const float atkC    = e.dynAtkCoef;
    const float relC    = e.dynRelCoef;
    const float holdMs  = e.dHold;
    const float holdInc = 1000.f * static_cast<float>(frames) / static_cast<float>(e.sampleRate);
    if (useSc) updateKeyFilter(e, sc);

    for (int i = 0; i < n; ++i) {
        const float xL = L[i], xR = R[i];
        const float bL = e.dynBand.runL(xL);
        const float bR = e.dynBand.runR(xR);

        // Уровень ключа: внешний SC или «что слышно в полосе».
        float lvl;
        if (useSc) {
            float k = sc.buffer[i] * sc.keyGain;
            if (sc.keyMode != 0) {
                const float y = e.kfB0 * k + e.kfZ1;
                e.kfZ1 = e.kfB1 * k - e.kfA1 * y + e.kfZ2;
                e.kfZ2 = e.kfB2 * k - e.kfA2 * y;
                k = y;
            }
            lvl = std::fabs(k);
        } else {
            lvl = std::max(std::fabs(xL + bL * gStatic), std::fabs(xR + bR * gStatic));
        }

        // Огибающая: attack → hold → release.
        if (lvl > e.dynEnv) {
            e.dynEnv = atkC * e.dynEnv + (1.f - atkC) * lvl;
            e.dynHoldMs = holdMs;
        } else if (e.dynHoldMs > 0.f) {
            e.dynHoldMs -= holdInc;
        } else {
            e.dynEnv = relC * e.dynEnv + (1.f - relC) * lvl;
        }

        // Подавление: превышение × (1 − 1/Ratio), не больше Range.
        const float envDb   = e.dynEnv > 1e-9f ? 20.f * std::log10(e.dynEnv) : -120.f;
        const float overDb  = envDb - thresh;
        const float targetDb = (overDb > 0.f) ? std::max(-range, -(overDb * slope)) : 0.f;

        float gr = e.dynGrDb;
        const float c = (targetDb < gr) ? atkC : relC;
        gr = c * gr + (1.f - c) * targetDb;
        e.dynGrDb = gr;

        const float gDyn = std::pow(10.f, (dGainDb + gr) / 20.f) - 1.f;
        L[i] = xL + bL * gDyn;
        R[i] = xR + bR * gDyn;
    }
}


// ---------------------------------------------------------------------------
// Моно-вариант EQ8: один буфер, один каскад, одна динамическая полоса.
// Вдвое дешевле process(L, R) и физически не может дать расхождения L/R.
// ---------------------------------------------------------------------------
void processMono(void* st, float* buf, PFrames frames, const ScParams& sc) {
    auto& e = *static_cast<State*>(st);
    refreshCoeffs(e);
    const int n = static_cast<int>(frames);

    if (e.peq && !hasEnabledCut(e)) {
        for (int b = 0; b < kBands; ++b) { if (e.resetFlag[b]) e.resetFlag[b] = 0; }
        e.peq->processMono(buf, n);
        if (e.lspFadeLeft > 0) {
            const float g0 = 1.f - static_cast<float>(e.lspFadeLeft) / static_cast<float>(State::kLspFadeLen);
            for (int i = 0; i < n; ++i) {
                const float g = g0 + (1.f - g0) * (static_cast<float>(i + 1) / static_cast<float>(n));
                buf[i] *= g;
            }
            e.lspFadeLeft -= n;
            if (e.lspFadeLeft < 0) e.lspFadeLeft = 0;
        }
    } else {
    if (e.lspFadeLeft) e.lspFadeLeft = 0;
        for (int b = 0; b < kBands; ++b) { if (e.resetFlag[b]) e.resetFlag[b] = 0; }
        run8Mono(e.bp, buf, n);

        for (int b = 0; b < kBands; ++b) {
            if (e.warmUp[b] == 0) continue;
            const float k = 0.25f * static_cast<float>(5 - e.warmUp[b]);
            for (int i = 0; i < n; ++i) buf[i] *= k;
            --e.warmUp[b];
        }

        for (int b = 0; b < kBands; ++b) {
            if (!e.enabled[b]) continue;
            const uint8_t t = e.type[b];
            if (!(cutNeedsExtra(e.order[b]) && (t == kTHighPass || t == kTLowPass))) continue;
            Biquad& bx = e.cutExtra[b];
            if (e.cutExtraRamp[b]) {
                e.cutExtraRamp[b] = 0;
                BiquadRamp r{}; r.begin(bx, n);
                runRamp(r, bx, false, buf, n);
            } else {
                for (int i = 0; i < n; ++i) buf[i] = bx.runL(buf[i]);
            }
        }
        for (int b = 0; b < kBands; ++b) {
            if (!e.enabled[b]) continue;
            const uint8_t t = e.type[b];
            if (!(cutNeedsExtra2(e.order[b]) && (t == kTHighPass || t == kTLowPass))) continue;
            Biquad& bx = e.cutExtra2[b];
            if (e.cutExtra2Ramp[b]) {
                e.cutExtra2Ramp[b] = 0;
                BiquadRamp r{}; r.begin(bx, n);
                runRamp(r, bx, false, buf, n);
            } else {
                for (int i = 0; i < n; ++i) buf[i] = bx.runL(buf[i]);
            }
        }
    }

    const float dGainDb  = e.dGain;
    const float range    = e.dRange;
    const float ratio    = e.dRatio;
    const float slope    = (ratio > 1.f) ? (1.f - 1.f / ratio) : 0.f;
    const bool  dynActive = (e.dEnabled != 0) && range > 1e-3f && !sc.keyOff;
    const float gStatic  = std::pow(10.f, dGainDb / 20.f) - 1.f;

    if (!dynActive) {
        if (std::fabs(gStatic) < 1e-6f) { e.dynGrDb = 0.f; return; }
        for (int i = 0; i < n; ++i) {
            const float x = buf[i];
            const float b = e.dynBand.runL(x);
            buf[i] = x + b * gStatic;
        }
        e.dynGrDb = 0.f;
        return;
    }

    const float thresh  = e.dThr;
    const bool  useSc   = sc.active && sc.buffer != nullptr;
    const float atkC    = e.dynAtkCoef;
    const float relC    = e.dynRelCoef;
    const float holdMs  = e.dHold;
    const float holdInc = 1000.f * static_cast<float>(frames) / static_cast<float>(e.sampleRate);
    if (useSc) updateKeyFilter(e, sc);

    for (int i = 0; i < n; ++i) {
        const float x = buf[i];
        const float b = e.dynBand.runL(x);

        float lvl;
        if (useSc) {
            float k = sc.buffer[i] * sc.keyGain;
            if (sc.keyMode != 0) {
                const float y = e.kfB0 * k + e.kfZ1;
                e.kfZ1 = e.kfB1 * k - e.kfA1 * y + e.kfZ2;
                e.kfZ2 = e.kfB2 * k - e.kfA2 * y;
                k = y;
            }
            lvl = std::fabs(k);
        } else {
            lvl = std::fabs(x + b * gStatic);
        }

        if (lvl > e.dynEnv) {
            e.dynEnv = atkC * e.dynEnv + (1.f - atkC) * lvl;
            e.dynHoldMs = holdMs;
        } else if (e.dynHoldMs > 0.f) {
            e.dynHoldMs -= holdInc;
        } else {
            e.dynEnv = relC * e.dynEnv + (1.f - relC) * lvl;
        }

        const float envDb   = e.dynEnv > 1e-9f ? 20.f * std::log10(e.dynEnv) : -120.f;
        const float overDb  = envDb - thresh;
        const float targetDb = (overDb > 0.f) ? std::max(-range, -(overDb * slope)) : 0.f;

        float gr = e.dynGrDb;
        const float c = (targetDb < gr) ? atkC : relC;
        gr = c * gr + (1.f - c) * targetDb;
        e.dynGrDb = gr;

        const float gDyn = std::pow(10.f, (dGainDb + gr) / 20.f) - 1.f;
        buf[i] = x + b * gDyn;
    }
}

int latency(const void*) { return 0; }

float meter(const void* st, int idx) {
    const auto& e = *static_cast<const State*>(st);
    if (idx == kMeterGr) return e.dynGrDb;
    return 0.f;
}

// --- Дескриптор ---

const ParamDesc kParams[kNumParams] = {
    // Полоса 1
    { "freq1", 20.f, 20000.f, kDefaultFreqs[0], 0, 1, "Hz" }, { "gain1", -24.f, 24.f, 0.f, 0, 0, "dB" },
    { "q1", 0.05f, 20.f, 0.7f, 0, 1, "" }, { "type1", 0.f, 6.f, 0.f, 1, 0, "" },
    { "enabled1", 0.f, 1.f, 1.f, 1, 0, "" }, { "order1", 0.f, 2.f, 0.f, 1, 0, "" },
    // Полоса 2
    { "freq2", 20.f, 20000.f, kDefaultFreqs[1], 0, 1, "Hz" }, { "gain2", -24.f, 24.f, 0.f, 0, 0, "dB" },
    { "q2", 0.05f, 20.f, 0.7f, 0, 1, "" }, { "type2", 0.f, 6.f, 0.f, 1, 0, "" },
    { "enabled2", 0.f, 1.f, 1.f, 1, 0, "" }, { "order2", 0.f, 2.f, 0.f, 1, 0, "" },
    // Полоса 3
    { "freq3", 20.f, 20000.f, kDefaultFreqs[2], 0, 1, "Hz" }, { "gain3", -24.f, 24.f, 0.f, 0, 0, "dB" },
    { "q3", 0.05f, 20.f, 0.7f, 0, 1, "" }, { "type3", 0.f, 6.f, 0.f, 1, 0, "" },
    { "enabled3", 0.f, 1.f, 1.f, 1, 0, "" }, { "order3", 0.f, 2.f, 0.f, 1, 0, "" },
    // Полоса 4
    { "freq4", 20.f, 20000.f, kDefaultFreqs[3], 0, 1, "Hz" }, { "gain4", -24.f, 24.f, 0.f, 0, 0, "dB" },
    { "q4", 0.05f, 20.f, 0.7f, 0, 1, "" }, { "type4", 0.f, 6.f, 0.f, 1, 0, "" },
    { "enabled4", 0.f, 1.f, 1.f, 1, 0, "" }, { "order4", 0.f, 2.f, 0.f, 1, 0, "" },
    // Полоса 5
    { "freq5", 20.f, 20000.f, kDefaultFreqs[4], 0, 1, "Hz" }, { "gain5", -24.f, 24.f, 0.f, 0, 0, "dB" },
    { "q5", 0.05f, 20.f, 0.7f, 0, 1, "" }, { "type5", 0.f, 6.f, 0.f, 1, 0, "" },
    { "enabled5", 0.f, 1.f, 1.f, 1, 0, "" }, { "order5", 0.f, 2.f, 0.f, 1, 0, "" },
    // Полоса 6
    { "freq6", 20.f, 20000.f, kDefaultFreqs[5], 0, 1, "Hz" }, { "gain6", -24.f, 24.f, 0.f, 0, 0, "dB" },
    { "q6", 0.05f, 20.f, 0.7f, 0, 1, "" }, { "type6", 0.f, 6.f, 0.f, 1, 0, "" },
    { "enabled6", 0.f, 1.f, 1.f, 1, 0, "" }, { "order6", 0.f, 2.f, 0.f, 1, 0, "" },
    // Полоса 7
    { "freq7", 20.f, 20000.f, kDefaultFreqs[6], 0, 1, "Hz" }, { "gain7", -24.f, 24.f, 0.f, 0, 0, "dB" },
    { "q7", 0.05f, 20.f, 0.7f, 0, 1, "" }, { "type7", 0.f, 6.f, 0.f, 1, 0, "" },
    { "enabled7", 0.f, 1.f, 1.f, 1, 0, "" }, { "order7", 0.f, 2.f, 0.f, 1, 0, "" },
    // Полоса 8
    { "freq8", 20.f, 20000.f, kDefaultFreqs[7], 0, 1, "Hz" }, { "gain8", -24.f, 24.f, 0.f, 0, 0, "dB" },
    { "q8", 0.05f, 20.f, 0.7f, 0, 1, "" }, { "type8", 0.f, 6.f, 0.f, 1, 0, "" },
    { "enabled8", 0.f, 1.f, 1.f, 1, 0, "" }, { "order8", 0.f, 2.f, 0.f, 1, 0, "" },
    // Динамическая полоса (id 48..58)
    { "dyn_freq",    20.f, 20000.f, 2000.f, 0, 1, "Hz" },
    { "dyn_gain",   -24.f,    24.f,    0.f, 0, 0, "dB" },
    { "dyn_q",       0.1f,   20.f,    1.f, 0, 1, ""   },
    { "dyn_enabled", 0.f,     1.f,    0.f, 1, 0, ""   },
    { "dyn_threshold", -80.f,  0.f,  -30.f, 0, 0, "dB" },
    { "dyn_ratio",   0.25f,  20.f,    4.f, 0, 1, ":"    },
    { "dyn_attack",  0.1f,  200.f,   10.f, 0, 1, "ms" },
    { "dyn_release", 5.f,  2000.f,  100.f, 0, 1, "ms" },
    { "dyn_range",   0.f,    36.f,   12.f, 0, 0, "dB" },
    { "dyn_mode",    0.f,     1.f,    0.f, 1, 0, ""   },
    { "dyn_hold",    0.f,  1000.f,   30.f, 0, 0, "ms" },
    // 59: тип динамической полосы (только LSP-путь). 0=bell, 1=shelf low,
    // 2=shelf high, 3=HP, 4=LP, 5=notch. Без LSP — всегда bell.
    { "dyn_type",    0.f,     5.f,    0.f, 1, 0, ""   },
};

const MeterDesc kMeters[1] = {
    { "dyn_gain_reduction", "dB" },
};

const KernelDesc kDesc = {
    "eq8",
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

const KernelDesc& eq8Desc() { return kDesc; }

} // namespace mixg::dsp
