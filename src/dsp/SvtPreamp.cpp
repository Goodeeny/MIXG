// MIX.G — басовый преамп Ampeg SVT (см. SvtPreamp.h). Порт SvtPreampBlock из
// Bass.G (GPL-3.0-or-later, 2026 Atakan Ünsever).
#include "dsp/SvtPreamp.h"
#include "dsp/ValveTables.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace mixg::dsp {

namespace {

using namespace svtparam;

constexpr double kPiD = 3.14159265358979323846;

// Биквад (порт Bass.G Biquad, LowPass 4500 Гц Q 0.707 — кабинетный срез).
// Раньше здесь был «недобиквад» с потерей b2/a2 — это и давало расхождение
// с Bass.G и неустойчивость на верхах.
struct BiquadLP {
    float sr = 48000.f;
    float c_b0 = 1.f, c_b1 = 0.f, c_b2 = 0.f, c_a1 = 0.f, c_a2 = 0.f;
    float x1 = 0.f, x2 = 0.f, y1 = 0.f, y2 = 0.f;

    void set(float freq, float q) {
        const double nyq = 0.5 * sr;
        double f = freq;
        if (!(f > 1.0)) f = 1.0;
        if (f > nyq * 0.99) f = nyq * 0.99;
        const double qq = (q > 0.05) ? q : 0.707;
        const double w0 = 2.0 * kPiD * f / sr;
        const double alpha = std::sin(w0) / (2.0 * qq);
        const double cw = std::cos(w0);
        const double b0 = (1 - cw) * 0.5, b1 = 1 - cw, b2 = b0;
        const double a0 = 1 + alpha, a1 = -2 * cw, a2 = 1 - alpha;
        c_b0 = static_cast<float>(b0 / a0);
        c_b1 = static_cast<float>(b1 / a0);
        c_b2 = static_cast<float>(b2 / a0);
        c_a1 = static_cast<float>(a1 / a0);
        c_a2 = static_cast<float>(a2 / a0);
    }
    inline float process(float x) {
        const float y = c_b0 * x + c_b1 * x1 + c_b2 * x2 - c_a1 * y1 - c_a2 * y2;
        x2 = x1; x1 = x;
        y2 = y1; y1 = (y > -1e-15f && y < 1e-15f) ? 0.f : y;
        return y;
    }
    void reset() { x1 = x2 = y1 = y2 = 0.f; }
};

// Тон-стек: коэффициенты + история (double, как в оригинале).
struct ToneStack {
    double tB0 = 1, tB1 = 0, tB2 = 0, tB3 = 0, tA0 = 1, tA1 = 0, tA2 = 0, tA3 = 0;
    // Предыдущие коэффициенты для ramp (плавный переход при вращении ручки).
    double pB0 = 1, pB1 = 0, pB2 = 0, pB3 = 0, pA0 = 1, pA1 = 0, pA2 = 0, pA3 = 0;
    uint8_t ramp = 0;
    double tx1 = 0, tx2 = 0, tx3 = 0, ty1 = 0, ty2 = 0, ty3 = 0;

    void reset() { tx1 = tx2 = tx3 = ty1 = ty2 = ty3 = 0.0; }
    void beginRamp() {
        pB0 = tB0; pB1 = tB1; pB2 = tB2; pB3 = tB3; pA0 = tA0; pA1 = tA1; pA2 = tA2; pA3 = tA3;
        ramp = 1;
    }
    inline double process(double x) {
        const double y = (tB0 * x + tB1 * tx1 + tB2 * tx2 + tB3 * tx3
                          - tA1 * ty1 - tA2 * ty2 - tA3 * ty3) / tA0;
        tx3 = tx2; tx2 = tx1; tx1 = x;
        ty3 = ty2; ty2 = ty1; ty1 = y;
        return y;
    }
    // То же с посэмпловым ramp коэффициентов (t=0..1 в блоке).
    inline double processRamp(double x, double t) {
        const double b0 = pB0 + (tB0 - pB0) * t;
        const double b1 = pB1 + (tB1 - pB1) * t;
        const double b2 = pB2 + (tB2 - pB2) * t;
        const double b3 = pB3 + (tB3 - pB3) * t;
        const double a0 = pA0 + (tA0 - pA0) * t;
        const double a1 = pA1 + (tA1 - pA1) * t;
        const double a2 = pA2 + (tA2 - pA2) * t;
        const double a3 = pA3 + (tA3 - pA3) * t;
        const double y = (b0 * x + b1 * tx1 + b2 * tx2 + b3 * tx3
                          - a1 * ty1 - a2 * ty2 - a3 * ty3) / a0;
        tx3 = tx2; tx2 = tx1; tx1 = x;
        ty3 = ty2; ty2 = ty1; ty1 = y;
        return y;
    }
};

struct State {
    double sr = 48000.0;
    float bassDb = 0.f, midDb = 0.f, trebleDb = 0.f;
    float drive = 0.3f;
    float volumeDb = 0.f;
    float volumeLin = 1.f;
    float dryDb = -80.f, wetDb = 0.f;   // dry/wet (дБ)
    float dryLin = 0.f, wetLin = 1.f;
    // Стартовые значения для ramp на блоке.
    float volumeLinPrev = 1.f;
    float dryLinPrev = 0.f, wetLinPrev = 1.f;

    float cBass = -999.f, cMid = -999.f, cTreble = -999.f, cVolume = -999.f;
    bool  coeffsValid = false;

    ToneStack tsL, tsR;
    BiquadLP cabL, cabR;
    double vfbL = 0.0, vfbR = 0.0;
    double fbLpCoeff = 0.99;

    // Метры уровня за блок (дБ, <=0): вход/выход слота.
    float meterIn  = -120.f;
    float meterOut = -120.f;
};

// Коэффициенты тон-стека (guitarix tonestack.dsp, среда `ampeg`).
inline void updateToneStack(State& s) {
    const double t = std::clamp(0.5 + s.trebleDb / 36.0, 0.0, 1.0);
    const double m = std::clamp(0.5 + s.midDb / 36.0, 0.0, 1.0);
    const double bassPot = std::clamp(0.5 + s.bassDb / 36.0, 0.0, 1.0);
    const double l = std::exp((bassPot - 1.0) * 3.4);

    const double R1 = 250e3, R2 = 1e6, R3 = 25e3, R4 = 32e3;
    const double C1 = 470e-12, C2 = 22e-9, C3 = 22e-9;

    const double b1 = t*C1*R1 + m*C3*R3 + l*(C1*R2 + C2*R2) + (C1*R3 + C2*R3);

    const double b2 = t*(C1*C2*R1*R4 + C1*C3*R1*R4) - m*m*(C1*C3*R3*R3 + C2*C3*R3*R3)
                    + m*(C1*C3*R1*R3 + C1*C3*R3*R3 + C2*C3*R3*R3)
                    + l*(C1*C2*R1*R2 + C1*C2*R2*R4 + C1*C3*R2*R4)
                    + l*m*(C1*C3*R2*R3 + C2*C3*R2*R3)
                    + (C1*C2*R1*R3 + C1*C2*R3*R4 + C1*C3*R3*R4);

    const double b3 = l*m*(C1*C2*C3*R1*R2*R3 + C1*C2*C3*R2*R3*R4)
                    - m*m*(C1*C2*C3*R1*R3*R3 + C1*C2*C3*R3*R3*R4)
                    + m*(C1*C2*C3*R1*R3*R3 + C1*C2*C3*R3*R3*R4)
                    + t*C1*C2*C3*R1*R3*R4 - t*m*C1*C2*C3*R1*R3*R4
                    + t*l*C1*C2*C3*R1*R2*R4;

    const double a1 = (C1*R1 + C1*R3 + C2*R3 + C2*R4 + C3*R4)
                    + m*C3*R3 + l*(C1*R2 + C2*R2);

    const double a2 = m*(C1*C3*R1*R3 - C2*C3*R3*R4 + C1*C3*R3*R3 + C2*C3*R3*R3)
                    + l*m*(C1*C3*R2*R3 + C2*C3*R2*R3)
                    - m*m*(C1*C3*R3*R3 + C2*C3*R3*R3)
                    + l*(C1*C2*R2*R4 + C1*C2*R1*R2 + C1*C3*R2*R4 + C2*C3*R2*R4)
                    + (C1*C2*R1*R4 + C1*C3*R1*R4 + C1*C2*R3*R4 + C1*C2*R1*R3 + C1*C3*R3*R4 + C2*C3*R3*R4);

    const double a3 = l*m*(C1*C2*C3*R1*R2*R3 + C1*C2*C3*R2*R3*R4)
                    - m*m*(C1*C2*C3*R1*R3*R3 + C1*C2*C3*R3*R3*R4)
                    + m*(C1*C2*C3*R3*R3*R4 + C1*C2*C3*R1*R3*R3 - C1*C2*C3*R1*R3*R4)
                    + l*C1*C2*C3*R1*R2*R4
                    + C1*C2*C3*R1*R3*R4;

    const double c = 2.0 * s.sr;

    ToneStack& ts = s.tsL;
    ts.tB0 = -b1*c - b2*c*c - b3*c*c*c;
    ts.tB1 = -b1*c + b2*c*c + 3*b3*c*c*c;
    ts.tB2 =  b1*c + b2*c*c - 3*b3*c*c*c;
    ts.tB3 =  b1*c - b2*c*c + b3*c*c*c;
    ts.tA0 = -1.0 - a1*c - a2*c*c - a3*c*c*c;
    ts.tA1 = -3.0 - a1*c + a2*c*c + 3*a3*c*c*c;
    ts.tA2 = -3.0 + a1*c + a2*c*c - 3*a3*c*c*c;
    ts.tA3 = -1.0 + a1*c - a2*c*c + a3*c*c*c;
    // R-канал: те же коэффициенты, своя история.
    s.tsR.tB0 = ts.tB0; s.tsR.tB1 = ts.tB1; s.tsR.tB2 = ts.tB2; s.tsR.tB3 = ts.tB3;
    s.tsR.tA0 = ts.tA0; s.tsR.tA1 = ts.tA1; s.tsR.tA2 = ts.tA2; s.tsR.tA3 = ts.tA3;
}

inline void refresh(State& s) {
    // ВАЖНО: state — сырой буфер (memset), C++ initializer'ы не работают.
    // Признак «коэффициенты ещё не считались»: коэффициент tB0 тон-стека
    // (всегда ненулевой после updateToneStack; при Bass/Mid/Treble=0 там
    // -b1*c, а не ~-500000). Начальное состояние ToneStack тоже 0 после memset.
    if (s.cBass != s.bassDb || s.cMid != s.midDb || s.cTreble != s.trebleDb ||
        !s.coeffsValid || s.tsL.tB0 == 0.0) {
        const bool first = (s.tsL.tB0 == 0.0) || !s.coeffsValid;
        if (!first) { s.tsL.beginRamp(); s.tsR.beginRamp(); }
        else { s.tsL.ramp = 0; s.tsR.ramp = 0; }
        s.cBass = s.bassDb; s.cMid = s.midDb; s.cTreble = s.trebleDb;
        updateToneStack(s);
    }
    // volumeLin-сентинел: 0 → пересчитать (state обнулён / reset).
    if (s.cVolume != s.volumeDb || s.volumeLin <= 0.f) {
        s.cVolume = s.volumeDb;
        s.volumeLin = std::pow(10.f, s.volumeDb / 20.f);
    }
    // Dry/wet: out = in*dryLin + processed*wetLin.
    s.dryLin = s.dryDb <= -79.5f ? 0.f : std::pow(10.f, s.dryDb / 20.f);
    s.wetLin = s.wetDb <= -79.5f ? 0.f : std::pow(10.f, s.wetDb / 20.f);
    s.coeffsValid = true;
}

bool init(void* st, int sr) {
    auto& s = *static_cast<State*>(st);
    s.sr = sr > 0 ? sr : 48000;
    s.cabL.sr = s.cabR.sr = static_cast<float>(s.sr);
    s.cabL.set(4500.f, 0.707f);
    s.cabR.c_b0 = s.cabL.c_b0; s.cabR.c_b1 = s.cabL.c_b1; s.cabR.c_b2 = s.cabL.c_b2;
    s.cabR.c_a1 = s.cabL.c_a1; s.cabR.c_a2 = s.cabL.c_a2;
    s.fbLpCoeff = std::exp(-2.0 * kPiD * 86.0 / s.sr);
    // state — сырой буфер (memset), поля по умолчанию НЕ инициализированы C++:
    s.vfbL = s.vfbR = 0.0;
    s.volumeLin = 1.f;
    s.bassDb = 0.f; s.midDb = 0.f; s.trebleDb = 0.f; s.drive = 0.3f; s.volumeDb = 0.f;
    s.dryDb = -80.f; s.wetDb = 0.f; s.dryLin = 0.f; s.wetLin = 1.f;
    s.cBass = -999.f; s.cMid = -999.f; s.cTreble = -999.f; s.cVolume = -999.f;
    s.coeffsValid = false;
    // Явный reset истории ToneStack (state обнулён потоком — не полагаемся на tB0).
    s.tsL = ToneStack{}; s.tsR = ToneStack{};
    updateToneStack(s);
    s.volumeLin = 1.f;
    s.volumeLinPrev = s.volumeLin;
    s.dryLinPrev = s.dryLin; s.wetLinPrev = s.wetLin;
    s.cBass = s.bassDb; s.cMid = s.midDb; s.cTreble = s.trebleDb; s.cVolume = s.volumeDb;
    s.coeffsValid = true;
    return true;
}

void reset(void* st) {
    auto& s = *static_cast<State*>(st);
    s.tsL.reset(); s.tsR.reset();
    s.cabL.reset(); s.cabR.reset();
    s.vfbL = s.vfbR = 0.0;
    s.volumeLin = std::pow(10.f, s.volumeDb / 20.f);
    s.volumeLinPrev = s.volumeLin;
    s.dryLinPrev = s.dryLin; s.wetLinPrev = s.wetLin;
}

void set(void* st, const float* v, bool) {
    auto& s = *static_cast<State*>(st);
    s.bassDb   = std::clamp(v[kBass], -18.f, 18.f);
    s.midDb    = std::clamp(v[kMid], -18.f, 18.f);
    s.trebleDb = std::clamp(v[kTreble], -18.f, 18.f);
    s.drive    = std::clamp(v[kDrive], 0.f, 1.f);
    s.volumeDb = std::clamp(v[kVolume], -36.f, 12.f);
    s.dryDb    = std::clamp(v[kDry], -80.f, 6.f);
    s.wetDb    = std::clamp(v[kWet], -80.f, 6.f);
    refresh(s);
}

// Ламповый каскад 12AX7 (guitarix tubestageF) + кабинет.
inline float runChanT(State& s, float input, bool right, float t, float volumeLin) {
    ToneStack& ts = right ? s.tsR : s.tsL;
    const double fb0 = right ? s.vfbR : s.vfbL;   // значение, не ссылка: выбор поля
    BiquadLP& cab = right ? s.cabR : s.cabL;      // через тернарник-ссылку GCC -O0 алиасил неверно

    const double y = ts.ramp ? ts.processRamp(static_cast<double>(input), t)
                             : ts.process(static_cast<double>(input));

    const double g = 1.0 + s.drive * 6.0;
    const int tb = valve::k12AX7;
    const int ri = valve::kRi250k;
    const double Rp = 100.0e3, Rk = 2700.0, Vk0 = 0.0, vplus = 250.0, divider = 40.0;
    const double VkC = Vk0 * (Rp / Rk);
    const double vpQ = valve::Ftube(tb, ri, -Vk0) + (VkC - vplus);

    const double vgk = g * y * 5.0 + fb0;
    const double ranode = valve::Ranode(tb, ri, vgk - Vk0);
    const double vp = valve::Ftube(tb, ri, vgk - Vk0) + (VkC - vplus);
    double out = (vp - vpQ) / (divider * 4.0);

    const double fbIn = out * (Rk / (Rp + ranode));
    const double fbNew = fbIn * (1.0 - s.fbLpCoeff) + fb0 * s.fbLpCoeff;
    // Явная запись в State (ссылка `fb` при -O0 с тернарным выбором полей
    // оказывалась алиасом не того поля — s.vfbL оставался мусором).
    if (right) s.vfbR = fbNew; else s.vfbL = fbNew;

    out = cab.process(static_cast<float>(out));
    return static_cast<float>(out * volumeLin);
}
inline float runChan(State& s, float input, bool right) {
    return runChanT(s, input, right, 1.f, s.volumeLin);
}

void process(void* st, float* L, float* R, PFrames frames, const ScParams&) {
    auto& s = *static_cast<State*>(st);
    refresh(s);
    const int n = static_cast<int>(frames);
    const bool stereo = (R != L);
    float inPk = 0.f, outPk = 0.f;
    // Ramp гейнов/тон-стека на блок (без ступеньки → нет щелчка при вращении).
    const float vLin0 = s.volumeLinPrev, vLin1 = s.volumeLin;
    const float dry0  = s.dryLinPrev,    dry1  = s.dryLin;
    const float wet0  = s.wetLinPrev,    wet1  = s.wetLin;
    const float invN = n > 1 ? 1.f / static_cast<float>(n - 1) : 1.f;
    for (int i = 0; i < n; ++i) {
        const float t = i * invN;
        const float vL = vLin0 + (vLin1 - vLin0) * t;
        const float dry = dry0 + (dry1 - dry0) * t;
        const float wet = wet0 + (wet1 - wet0) * t;
        const float l = L[i], r = stereo ? R[i] : l;
        const float ai = std::max(std::fabs(l), std::fabs(r));
        if (ai > inPk) inPk = ai;
        float outL = runChanT(s, l, false, t, vL);
        float outR = 0.f;
        if (stereo) outR = runChanT(s, R[i], true, t, vL);
        if (dry != 0.f || wet != 1.f) {
            outL = l * dry + outL * wet;
            if (stereo) outR = r * dry + outR * wet;
        }
        L[i] = outL;
        if (stereo) R[i] = outR;
        const float ao = std::max(std::fabs(outL), std::fabs(stereo ? outR : outL));
        if (ao > outPk) outPk = ao;
    }
    s.volumeLinPrev = s.volumeLin; s.dryLinPrev = s.dryLin; s.wetLinPrev = s.wetLin;
    s.tsL.ramp = 0; s.tsR.ramp = 0;
    s.meterIn  = inPk  > 1e-9f ? 20.f * std::log10(inPk)  : -120.f;
    s.meterOut = outPk > 1e-9f ? 20.f * std::log10(outPk) : -120.f;
}

float meter(const void* st, int idx) {
    const auto& s = *static_cast<const State*>(st);
    switch (idx) {
        case svtparam::kMeterIn:  return s.meterIn;
        case svtparam::kMeterOut: return s.meterOut;
        default: return 0.f;
    }
}

// Моно-вариант: только L-каскад (R не трогаем; при R==L process() уже
// однопроходный).
void processMono(void* st, float* buf, PFrames frames, const ScParams& sc) {
    process(st, buf, buf, frames, sc);
}

int latency(const void*) { return 0; }

const ParamDesc kParams[kNumParams] = {
    { "bass", -18.f, 18.f, 0.f, 0, 0, "dB", "Bass — НЧ-ручка тонального стека Ampeg" },
    { "mid", -18.f, 18.f, 0.f, 0, 0, "dB", "Mid — СЧ-ручка тонального стека Ampeg" },
    { "treble", -18.f, 18.f, 0.f, 0, 0, "dB", "Treble — ВЧ-ручка тонального стека Ampeg" },
    { "mid_freq", 0.f, 2.f, 1.f, 1, 0, "", "Mid frequency (fixed inductor in the Ampeg stack; compatibility only)" },
    { "drive", 0.f, 1.f, 0.3f, 0, 0, "", "Drive — степень перегруза лампового каскада" },
    { "volume", -36.f, 12.f, 0.f, 0, 0, "dB", "Volume — выходной уровень" },
    { "dry", -80.f, 6.f, -80.f, 0, 0, "dB" },
    { "wet", -80.f, 6.f,   0.f, 0, 0, "dB" },
};

const MeterDesc kMeters[kNumMeters] = {
    { "input_level",  "dB" },
    { "output_level", "dB" },
};

const KernelDesc kDesc = {
    "svtpreamp",
    kNumParams,
    kNumMeters,
    static_cast<uint32_t>(sizeof(State)),
    kParams,
    kMeters,
    &init, &reset, &set, &process, &processMono, &latency, &meter, nullptr,
    0, nullptr, nullptr, nullptr,
};

} // namespace

const KernelDesc& svtPreampDesc() { return kDesc; }

} // namespace mixg::dsp
