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
    float x1 = 0.f, x2 = 0.f, y1 = 0.f, y2 = 0.f;

    static inline float flush(float x) {
        return (x > -1.0e-15f && x < 1.0e-15f) ? 0.f : x;
    }
    void reset() { x1 = x2 = y1 = y2 = 0.f; }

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

    float driveGain = 1.f;
    float volumeLin = 1.f;

    // производные, пересчёт при изменении параметров
    float cAmpType = 0.f, cDriveDb = 0.f, cBassDb = 0.f, cMidDb = 0.f,
          cTrebleDb = 0.f, cPresenceDb = 0.f, cVolumeDb = 0.f, cValve = 0.f;

    Biquad bass, mid, treble, presence;    // L-канал
    Biquad bassR, midR, trebleR, presenceR; // R-канал (независимое состояние)
    double vfb = 0.0;        // ООС лампы L
    double vfbR = 0.0;       // ООС лампы R
    double fbLpCoeff = 0.99;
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

inline void refresh(State& s) {
    const float sr = static_cast<float>(s.sr);
    const bool typeChanged = s.cAmpType != s.ampType;
    const Voicing& v = kVoicings[voiceIndex(s.ampType)];

    if (s.cDriveDb != s.driveDb || typeChanged) {
        s.cDriveDb = s.driveDb;
        // trim вычитается: положительный — «больше запаса» (клипует меньше).
        s.driveGain = std::pow(10.f, (s.driveDb - v.driveTrimDb) / 20.f);
    }
    // volumeLin-сентинел: 0 -> пересчитать (после memset state или reset).
    if (s.volumeDb != s.cVolumeDb || s.volumeLin <= 0.f) {
        s.cVolumeDb = s.volumeDb;
        s.volumeLin = std::pow(10.f, s.volumeDb / 20.f);
    }
    // bass.c_b0 == 0 → коэффициенты ещё не считались (state обнулён после
    // memset/init до первого refresh) — считаем всегда.
    if (s.cBassDb != s.bassDb || s.cMidDb != s.midDb || s.cTrebleDb != s.trebleDb ||
        s.cPresenceDb != s.presenceDb || typeChanged || s.bass.c_b0 <= 0.f) {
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
    s.cAmpType = s.ampType; s.cDriveDb = s.driveDb;
    s.cBassDb = s.bassDb; s.cMidDb = s.midDb;
    s.cTrebleDb = s.trebleDb; s.cPresenceDb = s.presenceDb;
    s.cVolumeDb = s.volumeDb; s.cValve = s.valve;
    s.fbLpCoeff = std::exp(-2.0 * static_cast<double>(kPi) * 86.0 / static_cast<double>(s.sr));
    refresh(s);
    return true;
}

void reset(void* st) {
    auto& s = *static_cast<State*>(st);
    s.bass.reset(); s.mid.reset(); s.treble.reset(); s.presence.reset();
    s.bassR.reset(); s.midR.reset(); s.trebleR.reset(); s.presenceR.reset();
    s.vfb = s.vfbR = 0.0;
    s.volumeLin = std::pow(10.f, s.volumeDb / 20.f);
    s.driveGain = std::pow(10.f, (s.driveDb - kVoicings[voiceIndex(s.ampType)].driveTrimDb) / 20.f);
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
    refresh(s);
}

inline float runChan(State& s, float in, bool right) {
    const int vi = voiceIndex(s.ampType);
    const int vt = static_cast<int>(s.valve);
    float x = in * s.driveGain;
    if (vt > 0) {
        double& fb = right ? s.vfbR : s.vfb;
        const float vg = kValveGain[std::clamp(vt - 1, 0, 3)];
        x = saturateValve(vt - 1, x * vg, fb, s.fbLpCoeff);
    } else {
        x = saturateTanh(x, kVoicings[vi].asymmetry);
    }
    if (!right) {
        x = s.bass.process(x); x = s.mid.process(x);
        x = s.treble.process(x); x = s.presence.process(x);
    } else {
        x = s.bassR.process(x); x = s.midR.process(x);
        x = s.trebleR.process(x); x = s.presenceR.process(x);
    }
    return x * s.volumeLin;
}

void process(void* st, float* L, float* R, PFrames frames, const ScParams&) {
    auto& s = *static_cast<State*>(st);
    refresh(s);
    const int n = static_cast<int>(frames);
    const bool stereo = (R != L);
    for (int i = 0; i < n; ++i) {
        const float l = L[i];
        L[i] = runChan(s, l, false);
        if (stereo) R[i] = runChan(s, R[i], true);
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
};

const KernelDesc kDesc = {
    "ampsim",
    kNumParams,
    0,
    static_cast<uint32_t>(sizeof(State)),
    kParams,
    nullptr,
    &init, &reset, &set, &process, &processMono, &latency, nullptr, nullptr,
    0, nullptr, nullptr, nullptr,
};

} // namespace

const KernelDesc& ampSimDesc() { return kDesc; }

} // namespace mixg::dsp
