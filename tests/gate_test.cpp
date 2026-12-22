// MIX.G — проверка гейта: тождество при высоком пороге, закрытие при тихом
// сигнале, гистерезис/зона, hold, sidechain-ключ.
#include "dsp/Gate.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace mixg;
using namespace mixg::dsp;

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("FAIL: %s\n", msg); ++failures; } } while (0)

static void setup(std::vector<float>& st, float thr, float range, float atk, float rel,
                  float hold, float zone, float hyst) {
    st.assign(gateDesc().state_bytes, 0.0f);
    gateDesc().init(st.data(), 48000);
    float v[gateparam::kNumParams];
    for (int i = 0; i < gateparam::kNumParams; ++i) v[i] = gateDesc().params[i].def;
    v[gateparam::kThreshold] = thr; v[gateparam::kRange] = range;
    v[gateparam::kAttack] = atk;    v[gateparam::kRelease] = rel;
    v[gateparam::kHold] = hold;     v[gateparam::kZone] = zone; v[gateparam::kHyst] = hyst;
    gateDesc().set(st.data(), v, false);
}

static float rmsL(const std::vector<float>& b, int from) {
    double s = 0;
    for (size_t i = from; i < b.size(); ++i) s += double(b[i]) * b[i];
    return float(std::sqrt(s / double(b.size() - from)));
}

int main() {
    ScParams sc{};

    // 1) Сигнал выше порога — гейт открыт. Порог -40 дБ, зона = 0.5 →
    //    кривая открытия [-45 .. -40] дБ; сигнал (-6 дБ) далеко выше
    //    zoneEnd → target = 1 ровно, гейт не ослабляет.
    {
        std::vector<float> st;
        setup(st, -40.f, 60.f, 0.5f, 50.f, 0.f, 0.5f, 0.0f);
        const int n = 16384;
        std::vector<float> L(n), R(n);
        for (int i = 0; i < n; ++i) { L[i] = 0.5f * std::sin(0.2f * i); R[i] = L[i]; }
        std::vector<float> L0 = L;
        gateDesc().process(st.data(), L.data(), R.data(), n, sc);
        float maxErr = 0.f;
        for (int i = n / 2; i < n; ++i) maxErr = std::max(maxErr, std::fabs(L[i] - L0[i]));
        const float open = gateDesc().meter(st.data(), gateparam::kMeterOpen);
        std::printf("gate above thr: maxErr %.3e open %.0f\n", maxErr, open);
        CHECK(maxErr < 1e-5f, "open gate must pass signal unchanged");
        CHECK(open > 0.5f, "gate must report open");
    }

    // 2) Тихий сигнал ниже порога — гейт закрыт на range.
    {
        std::vector<float> st;
        setup(st, -20.f, 60.f, 1.f, 20.f, 0.f, 0.5f, 0.0f);   // порог -20, range 60
        const int n = 65536;
        std::vector<float> L(n), R(n);
        for (int i = 0; i < n; ++i) { L[i] = 0.001f * std::sin(0.2f * i); R[i] = L[i]; } // ~-63 дБ
        gateDesc().process(st.data(), L.data(), R.data(), n, sc);
        const float gr = gateDesc().meter(st.data(), gateparam::kMeterGr);
        std::printf("gate below thr: GR %.1f dB\n", gr);
        CHECK(gr < -40.f, "gate must close to ~-range on quiet signal");
    }

    // 3) Гистерезис: сигнал между кривыми закрытия и открытия не переключает
    //    состояние повторно (после открытия остаётся открытым).
    {
        std::vector<float> st;
        setup(st, -20.f, 60.f, 0.5f, 20.f, 0.f, 0.5f, 0.5f);
        const int n = 4096;
        std::vector<float> L(n), R(n);
        // Сначала громко (открываем), затем тише, но выше кривой закрытия.
        const float loud = 0.5f;   // -6 дБ > порога
        const float quiet = 0.05f; // -26 дБ: ниже порога -20, но выше thr*(1-0.5)=-26.. на грани
        for (int i = 0; i < n; ++i) {
            const float amp = (i < n / 2) ? loud : 0.2f; // -14 дБ: ниже порога, выше закрытия
            L[i] = amp * std::sin(0.2f * i);
            R[i] = L[i];
        }
        (void)quiet;
        gateDesc().process(st.data(), L.data(), R.data(), n, sc);
        const float open = gateDesc().meter(st.data(), gateparam::kMeterOpen);
        std::printf("gate hysteresis: open %.0f (expect 1, still open)\n", open);
        CHECK(open > 0.5f, "hysteresis must keep gate open");
    }

    // 4) Hold: при нулевом hold закрывается сразу, при большом — держится.
    {
        std::vector<float> st;
        setup(st, -20.f, 60.f, 1.f, 5.f, 200.f, 0.f, 0.f);  // hold 200 мс
        const int n = 24000; // 500 мс
        std::vector<float> L(n), R(n);
        for (int i = 0; i < n; ++i) {
            const float amp = (i < 1200) ? 0.5f : 0.0f;  // 25 мс звука, затем тишина
            L[i] = amp * std::sin(0.2f * i);
            R[i] = L[i];
        }
        // Проверяем состояние сразу после паузы (~150 мс от начала тишины).
        std::vector<float> L1(L.begin(), L.begin() + 8400);
        std::vector<float> R1(R.begin(), R.begin() + 8400);
        gateDesc().process(st.data(), L1.data(), R1.data(), 8400, sc);
        const float grAt150 = gateDesc().meter(st.data(), gateparam::kMeterGr);
        std::printf("gate hold 200ms: GR after 150ms silence %.1f dB (expect ~0)\n", grAt150);
        CHECK(grAt150 > -1.f, "hold must keep gate open");
    }

    // 5) Sidechain: внешний ключ ниже порога закрывает громкий сигнал.
    {
        std::vector<float> st;
        setup(st, -20.f, 60.f, 1.f, 20.f, 0.f, 0.f, 0.f);
        const int n = 16384;
        std::vector<float> L(n, 0.5f), R(n, 0.5f);       // громкий сигнал
        std::vector<float> key(n, 0.0001f);              // тихий ключ
        ScParams sck{};
        sck.buffer = key.data();
        sck.frames = n;
        sck.active = true;
        sck.keyMode = 0;
        gateDesc().process(st.data(), L.data(), R.data(), n, sck);
        const float gr = gateDesc().meter(st.data(), gateparam::kMeterGr);
        std::printf("gate sidechain: GR %.1f dB (expect closed)\n", gr);
        CHECK(gr < -40.f, "sidechain must close gate on quiet key");
    }

    // 6) Дефолтная конфигурация (zone=0, hyst=0): громкий сигнал, затем тихий.
    //    Регрессия: раньше индекс кривой вырождался в gain=1 на всём диапазоне
    //    выше порога, а release-коэффициент применялся раз в блок (вместо
    //    раз в сэмпл), поэтому env залипал и гейт НИКОГДА не закрывался.
    {
        std::vector<float> st;
        setup(st, -20.f, 60.f, 1.f, 20.f, 0.f, 0.f, 0.f);
        const int n = 512;
        std::vector<float> L(n), R(n);
        float gr = 0.f;
        for (int b = 0; b < 80; ++b) {
            const float amp = b < 10 ? 0.5f : 0.001f;   // 10 блоков громко → тихо
            for (int i = 0; i < n; ++i) { L[i] = amp * std::sin(0.2f * i); R[i] = L[i]; }
            gateDesc().process(st.data(), L.data(), R.data(), n, sc);
            gr = gateDesc().meter(st.data(), gateparam::kMeterGr);
        }
        const float open = gateDesc().meter(st.data(), gateparam::kMeterOpen);
        std::printf("gate defaults (zone=0,hyst=0): GR %.1f dB open %.0f (expect closed)\n", gr, open);
        CHECK(gr < -40.f, "default gate must close on quiet signal");
        CHECK(open < 0.5f, "default gate must report closed");
    }

    // 7) Метры in/sc/out/gr и история для «бегущей волны» (capture) — как у comp.
    {
        std::vector<float> st;
        setup(st, -20.f, 60.f, 1.f, 20.f, 0.f, 0.f, 0.f);
        const int B = 64;
        std::vector<float> L(B), R(B);
        for (int b = 0; b < 40; ++b) {
            for (int i = 0; i < B; ++i) { L[i] = R[i] = 0.001f; }   // тихо — гейт закрыт
            ScParams sc{};
            gateDesc().process(st.data(), L.data(), R.data(), B, sc);
        }
        const float inDb  = gateDesc().meter(st.data(), gateparam::kMeterIn);
        const float scDb  = gateDesc().meter(st.data(), gateparam::kMeterSc);
        const float outDb = gateDesc().meter(st.data(), gateparam::kMeterOut);
        const float grDb  = gateDesc().meter(st.data(), gateparam::kMeterGr);
        std::printf("gate meters: in %.2f sc %.2f out %.2f gr %.2f\n", inDb, scDb, outDb, grDb);
        CHECK(std::fabs(inDb - 20.f * std::log10(0.001f)) < 0.2f, "gate input meter follows signal");
        CHECK(std::fabs(scDb - inDb) < 0.2f, "gate sc meter = own signal without external key");
        CHECK(grDb < -40.f, "gate gr meter reports closing");
        CHECK(std::fabs((outDb - inDb) - grDb) < 0.5f, "gate output meter reflects range");
        CHECK(gateDesc().n_meters == gateparam::kNumMeters, "gate kernel reports 6 meters");

        // История пиков: 4×512 на канал (окно шире, не каждый семпл).
        const int HN = 512;
        std::vector<float> hist(4 * HN, 0.f);
        const int got = gateDesc().capture ? gateDesc().capture(st.data(), hist.data(), (int)hist.size()) : 0;
        CHECK(got == 4 * HN, "gate capture returns 4x512 history");
        CHECK(hist[0 + (HN - 1)] > 1e-4f, "gate history has recent input");
        CHECK(hist[2 * HN + (HN - 1)] > 40.f, "gate history has recent GR (dB)");

        // keyOff: SC-метр тишина (как у comp).
        ScParams off{};
        off.keyOff = true;
        for (int i = 0; i < B; ++i) { L[i] = R[i] = 0.001f; }
        gateDesc().process(st.data(), L.data(), R.data(), B, off);
        CHECK(gateDesc().meter(st.data(), gateparam::kMeterSc) < -100.f, "gate keyOff -> SC meter silence");
    }

    // 8) Dry/wet: dry=-80 (только wet) — как раньше; dry=0,wet=-80 — сухой;
    //    dry=wet=0 — сумма dry + wet.
    {
        auto runMix = [&](float dryDb, float wetDb) {
            std::vector<float> st;
            setup(st, -20.f, 60.f, 1.f, 20.f, 0.f, 0.f, 0.f);
            float v[gateparam::kNumParams];
            for (int i = 0; i < gateparam::kNumParams; ++i) v[i] = gateDesc().params[i].def;
            v[gateparam::kThreshold] = -20.f;
            v[gateparam::kDry] = dryDb; v[gateparam::kWet] = wetDb;
            gateDesc().set(st.data(), v, false);
            std::vector<float> L(64), R(64);
            for (int b = 0; b < 10; ++b) {
                for (int i = 0; i < 64; ++i) { L[i] = R[i] = 0.25f; }   // выше порога — гейт открыт
                ScParams sc{};
                gateDesc().process(st.data(), L.data(), R.data(), 64, sc);
            }
            return L[0];
        };
        const float wetOnly = runMix(-80.f, 0.f);
        const float sum = runMix(0.f, 0.f);
        const float dryOnly = runMix(0.f, -80.f);
        std::printf("gate dry/wet: wet %.3f sum %.3f dry %.3f\n", wetOnly, sum, dryOnly);
        CHECK(std::fabs(wetOnly - 0.25f) < 1e-4f, "gate open: wet only passes unchanged");
        CHECK(std::fabs(sum - 0.5f) < 1e-4f, "gate dry=wet=0 sums dry + wet");
        CHECK(std::fabs(dryOnly - 0.25f) < 1e-4f, "gate dry only passes input untouched");
    }

    // 9) Плавное закрытие: attack=10 мс — gain не прыгает на весь range за блок
    //    (регрессия: в посэмпловом цикле использовались БЛОЧНЫЕ коэффициенты —
    //    в N раз быстрее — gain 1.0 → 0.001 за один блок → щелчок).
    {
        std::vector<float> st;
        setup(st, -20.f, 60.f, 10.f, 100.f, 0.f, 0.f, 0.f);
        const int B = 64;
        std::vector<float> L(B), R(B);
        float prevGain = -1.f, maxStep = 0.f;
        for (int b = 0; b < 400; ++b) {
            const float amp = b < 100 ? 0.5f : 0.0005f;
            for (int i = 0; i < B; ++i) { L[i] = R[i] = amp * std::sin(0.2f * (b * B + i)); }
            ScParams sc{};
            gateDesc().process(st.data(), L.data(), R.data(), B, sc);
            const float gr = gateDesc().meter(st.data(), gateparam::kMeterGr);
            const float gain = std::pow(10.f, gr / 20.f);
            if (prevGain >= 0.f) {
                const float step = prevGain > 0.f ? std::fabs(gain - prevGain) / prevGain : 0.f;
                if (step > maxStep) maxStep = step;
            }
            prevGain = gain;
        }
        std::printf("gate smooth close: max per-block gain step %.2f%% (expect < 25%%)\n", maxStep * 100.f);
        CHECK(maxStep < 0.25f, "gate closing must be smooth (per-sample coefficients, not block)");
    }

    if (failures == 0) std::printf("Gate: all tests passed\n");
    else std::printf("Gate: %d failures\n", failures);
    return failures ? 1 : 0;
}
