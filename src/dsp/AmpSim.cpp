// MIX.G — симулятор усилителя (см. AmpSim.h). Порт AmpBlock/Biquad из Bass.G
// (GPL-3.0-or-later, 2026 Atakan Ünsever).
#include "dsp/AmpSim.h"
#include "dsp/ValveTables.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace mixg::dsp {

namespace {

using namespace ampsimparam;

constexpr float kPi = 3.14159265358979f;

// --- RBJ-биквад (как Bass.G Biquad.hpp) ---
struct Biquad {
    enum Type { LowShelf = 0, Peak = 1, HighShelf = 2 };
    float sr = 48000.f;
    float c_b0 = 1.f, c_b1 = 0.f, c_b2 = 0.f, c_a1 = 0.f, c_a2 = 0.f;
    // Предыдущие коэффициенты — для плавного перехода (ramp) на блоке:
    // при смене ручки не ступенька на границе блока, а интерполяция к новым
    // коэффициентам за блок (иначе — щелчок/хрип при вращении кноба, как в EQ8).
    float p_b0 = 1.f, p_b1 = 0.f, p_b2 = 0.f, p_a1 = 0.f, p_a2 = 0.f;
    uint8_t ramp = 0;
    float x1 = 0.f, x2 = 0.f, y1 = 0.f, y2 = 0.f;

    static inline float flush(float x) {
        return (x > -1.0e-15f && x < 1.0e-15f) ? 0.f : x;
    }
    void reset() { x1 = x2 = y1 = y2 = 0.f; }
    // Зафиксировать текущие коэффициенты как стартовые для ramp'а (вызывается
    // ДО setParams, если параметры будут меняться).
    void beginRamp() {
        p_b0 = c_b0; p_b1 = c_b1; p_b2 = c_b2; p_a1 = c_a1; p_a2 = c_a2; ramp = 1;
    }

    void setParams(Type type, float freq, float gainDB, float q) {
        const double nyq = 0.5 * sr;
        double f = freq;
        if (!(f > 1.0)) f = 1.0;
        if (f > nyq * 0.99) f = nyq * 0.99;
        double qq = q;
        if (!(qq > 0.05)) qq = 0.707;
        const double A = std::pow(10.0, gainDB / 40.0);
        const double w0 = 2.0 * kPi * f / sr;
        const double alpha = std::sin(w0) / (2.0 * qq);
        const double cw = std::cos(w0);
        double b0, b1, b2, a0, a1, a2;
        switch (type) {
        case LowShelf: {
            const double sA = std::sqrt(A);
            b0 = A * ((A + 1) - (A - 1) * cw + 2 * sA * alpha);
            b1 = 2 * A * ((A - 1) - (A + 1) * cw);
            b2 = A * ((A + 1) - (A - 1) * cw - 2 * sA * alpha);
            a0 = (A + 1) + (A - 1) * cw + 2 * sA * alpha;
            a1 = -2 * ((A - 1) + (A + 1) * cw);
            a2 = (A + 1) + (A - 1) * cw - 2 * sA * alpha;
        } break;
        case HighShelf: {
            const double sA = std::sqrt(A);
            b0 = A * ((A + 1) + (A - 1) * cw + 2 * sA * alpha);
            b1 = -2 * A * ((A - 1) + (A + 1) * cw);
            b2 = A * ((A + 1) + (A - 1) * cw - 2 * sA * alpha);
            a0 = (A + 1) - (A - 1) * cw + 2 * sA * alpha;
            a1 = 2 * ((A - 1) - (A + 1) * cw);
            a2 = (A + 1) - (A - 1) * cw - 2 * sA * alpha;
        } break;
        case Peak:
        default: {
            b0 = 1 + alpha * A; b1 = -2 * cw; b2 = 1 - alpha * A;
            a0 = 1 + alpha / A; a1 = -2 * cw; a2 = 1 - alpha / A;
        } break;
        }
        c_b0 = static_cast<float>(b0 / a0); c_b1 = static_cast<float>(b1 / a0);
        c_b2 = static_cast<float>(b2 / a0); c_a1 = static_cast<float>(a1 / a0);
        c_a2 = static_cast<float>(a2 / a0);
    }

    inline float process(float x) {
        const float y = c_b0 * x + c_b1 * x1 + c_b2 * x2 - c_a1 * y1 - c_a2 * y2;
        x2 = x1; x1 = x;
        y2 = y1; y1 = flush(y);
        return y;
    }
    // То же с посэмпловым ramp коэффициентов: nextB — новые (целевые) коэффициенты,
    // расчитанные setParams; idx (0..n-1) — позиция в блоке длины n.
    inline float processRamp(float x, float nextB0, float nextB1, float nextB2,
                             float nextA1, float nextA2, float t) {
        const float b0 = p_b0 + (nextB0 - p_b0) * t;
        const float b1 = p_b1 + (nextB1 - p_b1) * t;
        const float b2 = p_b2 + (nextB2 - p_b2) * t;
        const float a1 = p_a1 + (nextA1 - p_a1) * t;
        const float a2 = p_a2 + (nextA2 - p_a2) * t;
        const float y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
        x2 = x1; x1 = x;
        y2 = y1; y1 = flush(y);
        return y;
    }
};

struct Voicing {
    const char* name;
    float bassFreq, bassQ;
    float midFreq, midQ;
    float trebleFreq, trebleQ;
    float presenceFreq, presenceQ;
    float driveTrimDb;
    float asymmetry;
};

// 0..3 — гитарные, 4..7 — басовые (как kBassVoicings в Bass.G).
constexpr int kVoicingCount = 8;
const Voicing kVoicings[kVoicingCount] = {
    { "Modern",       120.f, 0.707f, 800.f, 1.0f, 3000.f, 0.707f, 5000.f, 0.7f,  0.f, 0.00f },
    { "Vintage",      100.f, 0.707f, 500.f, 0.9f, 4500.f, 0.707f, 4000.f, 0.6f,  6.f, 0.18f },
    { "Crunch",       150.f, 0.707f, 900.f, 1.3f, 2500.f, 0.707f, 5500.f, 0.7f, -4.f, 0.25f },
    { "Hi-Gain",       90.f, 0.707f, 600.f, 0.8f, 3500.f, 0.707f, 6500.f, 0.8f, -8.f, 0.08f },
    { "Bass Clean",    80.f, 0.707f, 500.f, 1.0f, 2500.f, 0.707f, 4000.f, 0.7f,  8.f, 0.00f },
    { "Bass Vintage",  70.f, 0.707f, 400.f, 0.9f, 2000.f, 0.707f, 3500.f, 0.6f, 10.f, 0.12f },
    { "Bass Tube",    100.f, 0.707f, 700.f, 1.2f, 3000.f, 0.707f, 4500.f, 0.7f,  2.f, 0.20f },
    { "Bass Fuzz",     90.f, 0.707f, 800.f, 0.8f, 3000.f, 0.707f, 5000.f, 0.8f, -4.f, 0.30f },
};

// ВАЖНО: state — сырой буфер (обнулён makeKernelState через memset), C++
// default member initializers к нему НЕ применяются. Поэтому ВСЕ поля,
// которые читаются до первого set() (sr, производные), init() обязан задать.
struct State {
    int sr = 48000;

    float ampType = 0.f;     // voice 0..7
    float driveDb = 8.f;
    float bassDb = 0.f, midDb = 0.f, trebleDb = 0.f, presenceDb = 0.f;
    float volumeDb = 0.f;
    float valve = 0.f;       // 0 tanh; 1..4 табличная лампа
    float dryDb = -80.f;     // dry/wet: dry в дБ (-80 = выкл)
    float wetDb = 0.f;       // wet в дБ (0 = unity)

    float driveGain = 1.f;
    float volumeLin = 1.f;
    float dryLin = 0.f, wetLin = 1.f;
    // Стартовые значения для ramp на блоке (от чего идём к текущим).
    float driveGainPrev = 1.f;
    float volumeLinPrev = 1.f;
    float dryLinPrev = 0.f, wetLinPrev = 1.f;

    // производные, пересчёт при изменении параметров
    float cAmpType = 0.f, cDriveDb = 0.f, cBassDb = 0.f, cMidDb = 0.f,
          cTrebleDb = 0.f, cPresenceDb = 0.f, cVolumeDb = 0.f, cValve = 0.f;

    Biquad bass, mid, treble, presence;    // L-канал
    Biquad bassR, midR, trebleR, presenceR; // R-канал (независимое состояние)
    double vfb = 0.0;        // ООС лампы L
    double vfbR = 0.0;       // ООС лампы R
    double fbLpCoeff = 0.99;

    // Метры уровня за блок (дБ, <=0): вход/выход слота.
    float meterIn  = -120.f;
    float meterOut = -120.f;
};

inline int voiceIndex(float t) {
    int i = static_cast<int>(std::lround(t));
    if (i < 0) i = 0;
    if (i >= kVoicingCount) i = kVoicingCount - 1;
    return i;
}

inline float saturateTanh(float x, float asym) {
    if (asym <= 0.f || x >= 0.f) return std::tanh(x);
    return std::tanh(x * (1.f - asym));
}

// Табличная лампа: tb 0..3 = 12AX7/6L6CG/EL34/6V6, ri = kRi250k.
inline float saturateValve(int tb, double x, double& fb, double fbLp) {
    const int ri = valve::kRi250k;
    const double Rp = 100.0e3, Rk = 2700.0, Vk0 = 0.0, vplus = 250.0, divider = 40.0;
    const double VkC = Vk0 * (Rp / Rk);
    const double vpQ = valve::Ftube(tb, ri, -Vk0) + (VkC - vplus);
    // x уже домножен на kValveGain[tb] в runChan (нормировка яркости/gain
    // таблицы к 12AX7), поэтому здесь просто *5 → домен сетки -5..5 В.
    const double vgk = x * 5.0 + fb;
    const double ranode = valve::Ranode(tb, ri, vgk - Vk0);
    const double vp = valve::Ftube(tb, ri, vgk - Vk0) + (VkC - vplus);
    const double out = (vp - vpQ) / (divider * 4.0);
    const double fbIn = out * (Rk / (Rp + ranode));
    fb = fbIn * (1.0 - fbLp) + fb * fbLp;
    if (!std::isfinite(out)) return 0.f;
    return static_cast<float>(out);
}

// Выравнивание громкости между типами лампы: таблицы Ftube у 6L6/EL34/6V6
// имеют куда меньший наклон около рабочей точки (≈ -1.6…-2.1 В/В против
// ≈ -17 у 12AX7), поэтому при одном и том же Drive 6L6/EL34 звучали на
// 18–24 дБ тише и почти не раскачивались. Коэффициент нормирует линейное
// усиление каскада к 12AX7 (эталон = 1.0): лампа влияет на характер
// насыщения, а не на громкость.
// Индексация: tb = valve - 1 (0 = 12AX7, 1 = 6L6, 2 = EL34, 3 = 6V6).
// Подобрано бинарным поиском по RMS (синус 100 Гц, вход 0.1, small-signal):
// все лампы дают ту же громкость, что 12AX7 (эталон 0.0437), различается
// только характер насыщения/клиппинга. 6L6/6V6 — таблицы с наклоном ~20 дБ
// слабее, EL34 — на ~17 дБ, поэтому множители большие.
constexpr float kValveGain[4] = {
    1.0f,    // 0: 12AX7
    5.16f,   // 1: 6L6
    4.15f,   // 2: EL34
    1.06f,   // 3: 6V6
};

// Выравнивание громкости между ГОЛОСАМИ (type 0..7): голоса имеют разные
// driveTrimDb/тембр/symmetry — при одном Drive звучали на 5–15 дБ громче/тише
// (Vintage/Bass Clean тише, Hi-Gain/Bass Fuzz громче). Множитель нормирует
// средний RMS каждого голоса к эталону (Modern, тип 0): голос влияет на
// тембр/характер, а не на громкость.
// Замер (синус 100 Гц, вход 0.1, драйв 0/6/12/18/30, среднее re 0.0707):
// без нормировки Modern 11.3, Vintage 5.7, Crunch 13.4, Hi-Gain 16.5,
// Bass Clean 4.6, Bass Vintage 2.3, Bass Tube 9.0, Bass Fuzz 13.2 дБ
// (разброс >14 дБ) — множитель = 10^((11.3 − avg_t)/20).
constexpr float kVoicingGain[kVoicingCount] = {
    1.00f,  // 0: Modern (эталон)
    1.905f, // 1: Vintage     (тише — поднимаем)
    0.785f, // 2: Crunch      (громче — опускаем)
    0.55f,  // 3: Hi-Gain     (сильно громче — опускаем)
    2.163f, // 4: Bass Clean  (тише — поднимаем)
    2.818f, // 5: Bass Vintage(самый тихий — сильно поднимаем)
    1.303f, // 6: Bass Tube
    0.804f, // 7: Bass Fuzz
};

inline float voicingGain(int vi) {
    return kVoicingGain[voiceIndex(static_cast<float>(vi))];
}

inline void refresh(State& s) {
    const float sr = static_cast<float>(s.sr);
    const bool typeChanged = s.cAmpType != s.ampType;
    const Voicing& v = kVoicings[voiceIndex(s.ampType)];

    if (s.cDriveDb != s.driveDb || typeChanged) {
        s.cDriveDb = s.driveDb;
        // trim вычитается: положительный — «больше запаса» (клипует меньше).
        s.driveGain = std::pow(10.f, (s.driveDb - v.driveTrimDb) / 20.f);
    }
    // volumeLin: Volume × нормировка громкости голоса (typeChanged — пересчёт).
    // volumeLin-сентинел: 0 -> пересчитать (после memset state или reset).
    const float vgain = voicingGain(voiceIndex(s.ampType));
    if (s.volumeDb != s.cVolumeDb || typeChanged || s.volumeLin <= 0.f) {
        s.cVolumeDb = s.volumeDb;
        s.volumeLin = std::pow(10.f, s.volumeDb / 20.f) * vgain;
    }
    // Dry/wet: out = in*dryLin + processed*wetLin.
    s.dryLin = s.dryDb <= -79.5f ? 0.f : std::pow(10.f, s.dryDb / 20.f);
    s.wetLin = s.wetDb <= -79.5f ? 0.f : std::pow(10.f, s.wetDb / 20.f);
    // bass.c_b0 == 0 → коэффициенты ещё не считались (state обнулён после
    // memset/init до первого refresh) — считаем всегда.
    if (s.cBassDb != s.bassDb || s.cMidDb != s.midDb || s.cTrebleDb != s.trebleDb ||
        s.cPresenceDb != s.presenceDb || typeChanged || s.bass.c_b0 <= 0.f) {
        const bool first = (s.bass.c_b0 <= 0.f) || typeChanged;
        // Зафиксировать текущие коэффициенты как старт для ramp'а на блоке
        // (плавный переход — без щелчка при вращении ручки).
        if (!first) {
            s.bass.beginRamp(); s.mid.beginRamp(); s.treble.beginRamp(); s.presence.beginRamp();
            s.bassR.beginRamp(); s.midR.beginRamp(); s.trebleR.beginRamp(); s.presenceR.beginRamp();
        } else {
            s.bass.ramp = s.mid.ramp = s.treble.ramp = s.presence.ramp = 0;
            s.bassR.ramp = s.midR.ramp = s.trebleR.ramp = s.presenceR.ramp = 0;
        }
        s.cBassDb = s.bassDb; s.cMidDb = s.midDb;
        s.cTrebleDb = s.trebleDb; s.cPresenceDb = s.presenceDb;
        const float pres = std::max(0.f, s.presenceDb);   // boost-only
        s.bass.setParams(Biquad::LowShelf,   v.bassFreq,     s.bassDb,     v.bassQ);
        s.mid.setParams(Biquad::Peak,        v.midFreq,      s.midDb,      v.midQ);
        s.treble.setParams(Biquad::HighShelf, v.trebleFreq,  s.trebleDb,   v.trebleQ);
        s.presence.setParams(Biquad::HighShelf, v.presenceFreq, pres,       v.presenceQ);
        // R-канал: те же коэффициенты, но СВОЁ состояние (не копируем z-историю).
        auto copyCoeffs = [](Biquad& dst, const Biquad& src) {
            dst.sr = src.sr;
            dst.c_b0 = src.c_b0; dst.c_b1 = src.c_b1; dst.c_b2 = src.c_b2;
            dst.c_a1 = src.c_a1; dst.c_a2 = src.c_a2;
            dst.p_b0 = src.c_b0; dst.p_b1 = src.c_b1; dst.p_b2 = src.c_b2;
            dst.p_a1 = src.c_a1; dst.p_a2 = src.c_a2;
        };
        copyCoeffs(s.bassR, s.bass);
        copyCoeffs(s.midR, s.mid);
        copyCoeffs(s.trebleR, s.treble);
        copyCoeffs(s.presenceR, s.presence);
    }
    if (typeChanged || s.cValve != s.valve) {
        s.cValve = s.valve;
        s.fbLpCoeff = std::exp(-2.0 * static_cast<double>(kPi) * 86.0 / static_cast<double>(sr));
    }
    s.cAmpType = s.ampType;
}

bool init(void* st, int sr) {
    auto& s = *static_cast<State*>(st);
    s.sr = sr > 0 ? sr : 48000;
    for (int ch = 0; ch < 2; ++ch) {
        Biquad* bq[4] = { &s.bass, &s.mid, &s.treble, &s.presence };
        if (ch) bq[0] = &s.bassR, bq[1] = &s.midR, bq[2] = &s.trebleR, bq[3] = &s.presenceR;
        for (Biquad* b : bq) { b->sr = static_cast<float>(s.sr); b->reset(); }
    }
    s.vfb = s.vfbR = 0.0;
    // Явная инициализация всех полей (state обнулён, initializer'ы не сработали):
    // пересчитать коэффициенты с текущими (нулевыми) значениями параметров.
    s.driveGain = 1.f;
    s.volumeLin = 1.f;
    s.driveGainPrev = 1.f; s.volumeLinPrev = 1.f;
    s.dryLinPrev = 0.f; s.wetLinPrev = 1.f;
    s.cAmpType = s.ampType; s.cDriveDb = s.driveDb;
    s.cBassDb = s.bassDb; s.cMidDb = s.midDb;
    s.cTrebleDb = s.trebleDb; s.cPresenceDb = s.presenceDb;
    s.cVolumeDb = s.volumeDb; s.cValve = s.valve;
    s.fbLpCoeff = std::exp(-2.0 * static_cast<double>(kPi) * 86.0 / static_cast<double>(s.sr));
    refresh(s);
    // На старте prev = текущие (без ramp из неинициализированных значений).
    s.driveGainPrev = s.driveGain; s.volumeLinPrev = s.volumeLin;
    s.dryLinPrev = s.dryLin; s.wetLinPrev = s.wetLin;
    return true;
}

void reset(void* st) {
    auto& s = *static_cast<State*>(st);
    s.bass.reset(); s.mid.reset(); s.treble.reset(); s.presence.reset();
    s.bassR.reset(); s.midR.reset(); s.trebleR.reset(); s.presenceR.reset();
    s.vfb = s.vfbR = 0.0;
    s.volumeLin = std::pow(10.f, s.volumeDb / 20.f) * voicingGain(voiceIndex(s.ampType));
    s.driveGain = std::pow(10.f, (s.driveDb - kVoicings[voiceIndex(s.ampType)].driveTrimDb) / 20.f);
    s.driveGainPrev = s.driveGain; s.volumeLinPrev = s.volumeLin;
    s.dryLinPrev = s.dryLin; s.wetLinPrev = s.wetLin;
}

void set(void* st, const float* v, bool) {
    auto& s = *static_cast<State*>(st);
    if (s.sr <= 0) s.sr = 48000;
    s.ampType    = std::clamp(v[kAmpType], 0.f, static_cast<float>(kVoicingCount - 1));
    s.driveDb    = std::clamp(v[kDrive], 0.f, 36.f);
    s.bassDb     = std::clamp(v[kBass], -18.f, 18.f);
    s.midDb      = std::clamp(v[kMid], -18.f, 18.f);
    s.trebleDb   = std::clamp(v[kTreble], -18.f, 18.f);
    s.presenceDb = std::clamp(v[kPresence], 0.f, 18.f);
    s.volumeDb   = std::clamp(v[kVolume], -36.f, 12.f);
    s.valve      = std::clamp(std::round(v[kValve]), 0.f, 4.f);
    s.dryDb      = std::clamp(v[kDry], -80.f, 6.f);
    s.wetDb      = std::clamp(v[kWet], -80.f, 6.f);
    refresh(s);
}

// Посэмпловая обработка канала с плавным переходом (t = 0..1 внутри блока):
// драйв/громкость интерполируются, биквады — если у них выставлен ramp.
inline float runChanT(State& s, float in, bool right, float t,
                      float driveGain, float volumeLin) {
    const int vi = voiceIndex(s.ampType);
    const int vt = static_cast<int>(s.valve);
    float x = in * driveGain;
    if (vt > 0) {
        double& fb = right ? s.vfbR : s.vfb;
        const float vg = kValveGain[std::clamp(vt - 1, 0, 3)];
        x = saturateValve(vt - 1, x * vg, fb, s.fbLpCoeff);
    } else {
        x = saturateTanh(x, kVoicings[vi].asymmetry);
    }
    auto runBq = [&](Biquad& bq) {
        if (bq.ramp) return bq.processRamp(x, bq.c_b0, bq.c_b1, bq.c_b2, bq.c_a1, bq.c_a2, t);
        return bq.process(x);
    };
    if (!right) {
        x = runBq(s.bass); x = runBq(s.mid);
        x = runBq(s.treble); x = runBq(s.presence);
    } else {
        x = runBq(s.bassR); x = runBq(s.midR);
        x = runBq(s.trebleR); x = runBq(s.presenceR);
    }
    return x * volumeLin;
}
inline float runChan(State& s, float in, bool right) {
    return runChanT(s, in, right, 1.f, s.driveGain, s.volumeLin);
}

void process(void* st, float* L, float* R, PFrames frames, const ScParams&) {
    auto& s = *static_cast<State*>(st);
    refresh(s);
    const int n = static_cast<int>(frames);
    const bool stereo = (R != L);
    float inPk = 0.f, outPk = 0.f;
    // Ramp параметров на блок (без ступеньки на границе блока — нет щелчка
    // при вращении кнобов): гейны линейно, коэффициенты биквадов — processRamp.
    const float dGain0 = s.driveGainPrev,  dGain1 = s.driveGain;
    const float vLin0  = s.volumeLinPrev,  vLin1  = s.volumeLin;
    const float dry0   = s.dryLinPrev,     dry1   = s.dryLin;
    const float wet0   = s.wetLinPrev,     wet1   = s.wetLin;
    const float invN = n > 1 ? 1.f / static_cast<float>(n - 1) : 1.f;
    for (int i = 0; i < n; ++i) {
        const float t = i * invN;
        const float dG = dGain0 + (dGain1 - dGain0) * t;
        const float vL = vLin0  + (vLin1  - vLin0)  * t;
        const float dry = dry0 + (dry1 - dry0) * t;
        const float wet = wet0 + (wet1 - wet0) * t;
        const float l = L[i], r = stereo ? R[i] : l;
        const float ai = std::max(std::fabs(l), std::fabs(r));
        if (ai > inPk) inPk = ai;
        float outL = runChanT(s, l, false, t, dG, vL);
        float outR = 0.f;
        if (stereo) outR = runChanT(s, R[i], true, t, dG, vL);
        if (dry != 0.f || wet != 1.f) {
            // Dry/wet: out = in*dry + processed*wet (как в компрессоре/гейте).
            outL = l * dry + outL * wet;
            if (stereo) outR = r * dry + outR * wet;
        }
        L[i] = outL;
        if (stereo) R[i] = outR;
        const float ao = std::max(std::fabs(outL), std::fabs(stereo ? outR : outL));
        if (ao > outPk) outPk = ao;
    }
    // Конец блока — текущие значения становятся стартовыми для следующего.
    s.driveGainPrev = s.driveGain; s.volumeLinPrev = s.volumeLin;
    s.dryLinPrev = s.dryLin; s.wetLinPrev = s.wetLin;
    s.bass.ramp = s.mid.ramp = s.treble.ramp = s.presence.ramp = 0;
    s.bassR.ramp = s.midR.ramp = s.trebleR.ramp = s.presenceR.ramp = 0;
    s.meterIn  = inPk  > 1e-9f ? 20.f * std::log10(inPk)  : -120.f;
    s.meterOut = outPk > 1e-9f ? 20.f * std::log10(outPk) : -120.f;
}

float meter(const void* st, int idx) {
    const auto& s = *static_cast<const State*>(st);
    switch (idx) {
        case ampsimparam::kMeterIn:  return s.meterIn;
        case ampsimparam::kMeterOut: return s.meterOut;
        default: return 0.f;
    }
}

void processMono(void* st, float* buf, PFrames frames, const ScParams& sc) {
    process(st, buf, buf, frames, sc);
}

int latency(const void*) { return 0; }

const ParamDesc kParams[kNumParams] = {
    { "type", 0.f, 7.f, 0.f, 1, 0, "", "Amp voicing: 0 Modern, 1 Vintage, 2 Crunch, 3 Hi-Gain, 4 Bass Clean, 5 Bass Vintage, 6 Bass Tube, 7 Bass Fuzz" },
    { "drive", 0.f, 36.f, 8.f, 0, 0, "dB", "Drive — преамповый перегруз" },
    { "bass", -18.f, 18.f, 0.f, 0, 0, "dB", "Bass — тембр НЧ" },
    { "mid", -18.f, 18.f, 0.f, 0, 0, "dB", "Mid — тембр СЧ" },
    { "treble", -18.f, 18.f, 0.f, 0, 0, "dB", "Treble — тембр ВЧ" },
    { "presence", 0.f, 18.f, 0.f, 0, 0, "dB", "Presence — ВЧ-окрестность над Treble (только буст)" },
    { "volume", -36.f, 12.f, 0.f, 0, 0, "dB", "Volume — выходной уровень" },
    { "valve", 0.f, 4.f, 0.f, 1, 0, "", "Valve: 0 tanh, 1 12AX7, 2 6L6, 3 EL34, 4 6V6" },
    { "dry", -80.f, 6.f, -80.f, 0, 0, "dB" },
    { "wet", -80.f, 6.f,   0.f, 0, 0, "dB" },
};

const MeterDesc kMeters[kNumMeters] = {
    { "input_level",  "dB" },
    { "output_level", "dB" },
};

const KernelDesc kDesc = {
    "ampsim",
    kNumParams,
    kNumMeters,
    static_cast<uint32_t>(sizeof(State)),
    kParams,
    kMeters,
    &init, &reset, &set, &process, &processMono, &latency, &meter, nullptr,
    0, nullptr, nullptr, nullptr,
};

} // namespace

const KernelDesc& ampSimDesc() { return kDesc; }

} // namespace mixg::dsp
