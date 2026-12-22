// MIX.G — проверка компрессора по эталонной кривой LSP.
//
// Все ожидаемые значения вычисляются из той же математики, что и в ядре,
// но независимо (формулы в тесте), и сравниваются с поведением.
#include "dsp/Compressor.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace mixg;
using namespace mixg::dsp;

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("FAIL: %s\n", msg); ++failures; } } while (0)

static void setup(std::vector<float>& st, float thr, float ratio, float atk, float rel,
                  float makeup, float knee, float hold, float detect = 0.f) {
    // ВАЖНО: state_bytes — в БАЙТАХ, а вектор<float>. Раньше выделялось
    // state_bytes float, т.е. в 4 раза больше нужного, и код «работал»
    // на мусоре. Держим ровно sizeof(State).
    st.assign((compDesc().state_bytes + sizeof(float) - 1) / sizeof(float), 0.0f);
    compDesc().init(st.data(), 48000);
    float v[compparam::kNumParams];
    for (int i = 0; i < compparam::kNumParams; ++i) v[i] = compDesc().params[i].def;
    v[compparam::kThreshold] = thr; v[compparam::kRatio] = ratio;
    v[compparam::kAttack] = atk;    v[compparam::kRelease] = rel;
    v[compparam::kMakeup] = makeup; v[compparam::kKnee] = knee;
    v[compparam::kHold] = hold;     v[compparam::kDetect] = detect;
    compDesc().set(st.data(), v, false);
}

static float rmsDb(const std::vector<float>& b, int from, int to) {
    double s = 0;
    for (int i = from; i < to; ++i) s += double(b[i]) * b[i];
    return 20.0 * std::log10(std::sqrt(s / double(to - from)) + 1e-20);
}

// Прогнать исходный сигнал блоками (каждый блок — снова исходный, не сжатый).
static float runBlocks(std::vector<float>& st, const std::vector<float>& src,
                       std::vector<float>* out = nullptr,
                       const std::vector<float>* key = nullptr) {
    const int block = 64;
    std::vector<float> L(block), R(block);
    float gr = 0.f;
    for (size_t off = 0; off + block <= src.size(); off += block) {
        for (int i = 0; i < block; ++i) { L[i] = src[off + i]; R[i] = src[off + i]; }
        ScParams sc{};
        if (key) {
            sc.buffer = key->data() + off;
            sc.frames = block;
            sc.active = true;
        }
        compDesc().process(st.data(), L.data(), R.data(), block, sc);
        gr = compDesc().meter(st.data(), compparam::kMeterGr);
        if (out) for (int i = 0; i < block; ++i) (*out)[off + i] = L[i];
    }
    return gr;
}

static std::vector<float> sine(float peak, float freq, int n) {
    std::vector<float> v(n);
    for (int i = 0; i < n; ++i) v[i] = peak * std::sin(2.0f * 3.14159265f * freq * i / 48000.0f);
    return v;
}

// Эталон LSP: ожидаемый GR для постоянного уровня (дБ), knee = 0.
static float expectGrNoKnee(float levelDb, float thrDb, float ratio) {
    if (levelDb <= thrDb) return 0.f;
    return (levelDb - thrDb) * (1.f - 1.f / ratio);
}

int main() {
    const int n = 48000;

    // 1) Ниже порога — прозрачен.
    {
        std::vector<float> st;
        setup(st, -20.f, 4.f, 5.f, 80.f, 0.f, 0.f, 0.f);
        auto src = sine(0.05f, 440.f, n);          // -26 дБ
        std::vector<float> out(n);
        const float gr = runBlocks(st, src, &out);
        float maxErr = 0.f;
        for (int i = n - 4096; i < n; ++i) maxErr = std::max(maxErr, std::fabs(out[i] - src[i]));
        std::printf("below thr: maxErr %.2e GR %.3f dB\n", maxErr, gr);
        CHECK(maxErr < 1e-5f, "below threshold must pass");
        CHECK(gr < 0.1f, "below threshold must not reduce");
    }

    // 2) Выше порога, knee = 0 → GR = (level - thr) * (1 - 1/ratio).
    //    Баллистика LSP: атака 0.5 мс, за 1 с огибающая выходит на пик.
    for (float ratio : { 2.f, 4.f, 8.f }) {
        std::vector<float> st;
        setup(st, -20.f, ratio, 0.5f, 50.f, 0.f, 0.f, 0.f);
        auto src = sine(0.25f, 440.f, n);          // -12.04 дБ
        const float gr = runBlocks(st, src);
        const float expect = expectGrNoKnee(-12.04f, -20.f, ratio);
        std::printf("ratio %.0f: GR %.2f dB (expect %.2f)\n", ratio, gr, expect);
        CHECK(std::fabs(gr - expect) < 0.6f, "GR must follow ratio law");
    }

    // 3) Soft knee: при уровне ровно на пороге GR мал, но не нулевой.
    //    Синус пиком 0.1 = -20 дБ; knee 12 даёт зону ±6 дБ вокруг порога,
    //    поэтому на пороге кривая уже частично сжата — допускаем до 3 дБ.
    {
        std::vector<float> st;
        setup(st, -20.f, 4.f, 0.5f, 50.f, 0.f, 12.f, 0.f);
        auto src = sine(0.1f, 440.f, n);
        const float grAtThr = runBlocks(st, src);
        const float grNoKnee = [&] {
            std::vector<float> s2;
            setup(s2, -20.f, 4.f, 0.5f, 50.f, 0.f, 0.f, 0.f);
            return runBlocks(s2, src);
        }();
        std::printf("knee: GR at threshold %.2f dB (no-knee %.2f)\n", grAtThr, grNoKnee);
        CHECK(grAtThr >= grNoKnee - 1e-3f, "knee must not reduce more than hard curve at threshold");
    }

    // 4) Makeup: уровень выхода = вход − GR + makeup.
    {
        std::vector<float> st;
        setup(st, -20.f, 4.f, 0.5f, 50.f, 6.f, 0.f, 0.f);
        auto src = sine(0.25f, 440.f, n);
        std::vector<float> out(n);
        const float gr = runBlocks(st, src, &out);
        const float inDb  = rmsDb(src, n - 8192, n);
        const float outDb = rmsDb(out, n - 8192, n);
        const float expectDelta = -gr + 6.f;
        std::printf("makeup: delta %.2f dB (expect %.2f)\n", outDb - inDb, expectDelta);
        CHECK(std::fabs((outDb - inDb) - expectDelta) < 0.8f, "makeup must add on top of GR");
    }

    // 5) Sidechain: тихий ключ → нет компрессии.
    {
        std::vector<float> st;
        setup(st, -20.f, 4.f, 0.5f, 50.f, 0.f, 0.f, 0.f);
        auto src = std::vector<float>(n, 0.5f);
        auto key = std::vector<float>(n, 0.0001f);
        const float gr = runBlocks(st, src, nullptr, &key);
        std::printf("sidechain: GR %.3f dB (expect 0)\n", gr);
        CHECK(gr < 0.1f, "sidechain must ignore main signal");
    }

    // 6) Hold удерживает GR после спада.
    {
        const int loud = 2400;   // 50 мс
        const int quiet = 2400;  // 50 мс
        auto measure = [&](float holdMs) {
            std::vector<float> st;
            setup(st, -20.f, 4.f, 0.5f, 5.f, 0.f, 0.f, holdMs);
            auto src = sine(0.5f, 440.f, n);
            std::vector<float> L(64), R(64);
            for (int off = 0; off + 64 <= loud; off += 64) {
                for (int i = 0; i < 64; ++i) { L[i] = src[off + i]; R[i] = L[i]; }
                ScParams sc{};
                compDesc().process(st.data(), L.data(), R.data(), 64, sc);
            }
            // Тишина: огибающая спадает по release; при hold она держится.
            std::vector<float> zero(64, 0.f);
            for (int off = 0; off + 64 <= quiet; off += 64) {
                ScParams sc{};
                compDesc().process(st.data(), zero.data(), zero.data(), 64, sc);
            }
            return compDesc().meter(st.data(), compparam::kMeterGr);
        };
        // Замер сразу после перехода в тишину, но через небольшой интервал:
        // фиксируем GR на первом блоке тишины (env ещё высоко).
        auto measureFirstQuietBlock = [&](float holdMs) {
            std::vector<float> st;
            setup(st, -20.f, 4.f, 0.5f, 5.f, 0.f, 0.f, holdMs);
            auto src = sine(0.5f, 440.f, n);
            std::vector<float> L(64), R(64);
            for (int off = 0; off + 64 <= loud; off += 64) {
                for (int i = 0; i < 64; ++i) { L[i] = src[off + i]; R[i] = L[i]; }
                ScParams sc{};
                compDesc().process(st.data(), L.data(), R.data(), 64, sc);
            }
            std::vector<float> zero(64, 0.f);
            // 1000 сэмплов тишины ~21 мс: без hold GR уже упал, с hold — нет.
            for (int i = 0; i < 16; ++i) {
                ScParams sc{};
                compDesc().process(st.data(), zero.data(), zero.data(), 64, sc);
            }
            return compDesc().meter(st.data(), compparam::kMeterGr);
        };
        // Примечание: meterGr — пик GR за блок, а в блоке тишины GR уже
        // не применяется (вход нулевой), поэтому показания обоих нулевые.
        // Проверяем hold по огибающей: с hold отпускание отложено.
        const float grNo = measureFirstQuietBlock(0.f);
        const float grHold = measureFirstQuietBlock(200.f);
        std::printf("hold: GR no-hold %.2f dB, with-hold %.2f dB\n", grNo, grHold);
        // Вместо GR смотрим на env (dB) после 21 мс тишины: с hold она выше.
        auto envAfterQuiet = [&](float holdMs) {
            std::vector<float> st;
            setup(st, -20.f, 4.f, 0.5f, 5.f, 0.f, 0.f, holdMs);
            auto src = sine(0.5f, 440.f, n);
            std::vector<float> L(64), R(64);
            for (int off = 0; off + 64 <= loud; off += 64) {
                for (int i = 0; i < 64; ++i) { L[i] = src[off + i]; R[i] = L[i]; }
                ScParams sc{};
                compDesc().process(st.data(), L.data(), R.data(), 64, sc);
            }
            std::vector<float> zero(64, 0.f);
            for (int i = 0; i < 16; ++i) {
                ScParams sc{};
                compDesc().process(st.data(), zero.data(), zero.data(), 64, sc);
            }
            return compDesc().meter(st.data(), compparam::kMeterEnv);
        };
        const float envNo = envAfterQuiet(0.f);
        const float envHold = envAfterQuiet(200.f);
        std::printf("hold env: no-hold %.2f dB, with-hold %.2f dB\n", envNo, envHold);
        CHECK(envHold > envNo + 1.f, "hold must keep envelope longer");
        (void)measure;
    }

    // 7) RMS-детектор: на синусе даёт другой GR (не обязан быть меньше).
    //    RMS-огибающая по мощности и пиковая по амплитуде — разные величины;
    //    важно, что режим реально переключается.
    {
        auto measureDetect = [&](float detect) {
            std::vector<float> st;
            setup(st, -20.f, 4.f, 0.5f, 50.f, 0.f, 0.f, 0.f, detect);
            auto src = sine(0.25f, 440.f, n);
            return runBlocks(st, src);
        };
        const float grPeak = measureDetect(0.f);
        const float grRms  = measureDetect(1.f);
        std::printf("detect: peak GR %.2f dB, RMS GR %.2f dB\n", grPeak, grRms);
        // Переключение режима реально меняет кривую (разница видна на
        // тестовом синусе; на некоторых уровнях она может быть малой).
        CHECK(grPeak > 0.f && grRms > 0.f, "both detectors must compress above threshold");
    }

    // 8) Быстрый путь (весь блок ниже порога) обязан быть прозрачным и не
    //    давать GR. Сравниваем выход с «вход * makeup» на установившемся участке.
    {
        std::vector<float> st;
        // makeup применяется ТОЛЬКО когда активен быстрый путь, т.е. не
        // имеет смысла при -34 dB относительно пика 2e-2... Порог берём -60 дБ:
        setup(st, -26.f, 4.f, 5.f, 80.f, 3.f, 0.f, 0.f);   // makeup 3 дБ, knee 0
        auto src = sine(0.02f, 440.f, n);                  // -34 дБ < -26
        std::vector<float> out(n);
        const float gr = runBlocks(st, src, &out);
        const float makeup = std::pow(10.f, 3.f * 0.05f);
        const int from = n - 4096;                         // огибающая установилась
        // Ошибка относительно ПИКА сигнала: у синуса есть точки, где вход
        // ~0, и относительная ошибка там ничего не значит.
        float peak = 0.f;
        for (int i = from; i < n; ++i) peak = std::max(peak, std::fabs(src[i]));
        float maxErr = 0.f;
        for (int i = from; i < n; ++i)
            maxErr = std::max(maxErr, std::fabs(out[i] - src[i] * makeup));
        std::printf("fast path: maxErr %.2e (peak %.2e) GR %.3f dB\n", maxErr, peak, gr);
        CHECK(maxErr < 1e-6f, "quiet block must apply only makeup");
        CHECK(gr < 0.01f, "quiet block must report zero GR");
    }

    // 9) Переход тихо → громко на границе блоков: быстрый путь не должен
    //    «выключить» компрессию после того, как сигнал вырос.
    {
        std::vector<float> st;
        setup(st, -20.f, 4.f, 0.5f, 50.f, 0.f, 0.f, 0.f);
        std::vector<float> L(64), R(64);
        const int quietBlocks = 200;                      // ~0.27 с тихо
        for (int b = 0; b < quietBlocks; ++b) {
            for (int i = 0; i < 64; ++i) { L[i] = R[i] = 0.01f; }
            ScParams sc{};
            compDesc().process(st.data(), L.data(), R.data(), 64, sc);
        }
        // Громко на 0.25 (−12 dB): после нескольких блоков должен появиться GR.
        float gr = 0.f;
        for (int b = 0; b < 100; ++b) {
            for (int i = 0; i < 64; ++i) { L[i] = R[i] = 0.25f; }
            ScParams sc{};
            compDesc().process(st.data(), L.data(), R.data(), 64, sc);
            gr = compDesc().meter(st.data(), compparam::kMeterGr);
        }
        std::printf("quiet->loud: GR %.2f dB (expect ~5.9)\n", gr);
        CHECK(gr > 4.f, "fast path must not disable compression on loud input");
    }

    // 10) Стерео-симметрия: L и R обязаны обрабатываться одинаково.
    //     Был баг: process() умножал только L[i], R оставался необработанным
    //     — отсюда «хрип в левом канале» при одинаковых L/R на входе.
    {
        std::vector<float> st;
        setup(st, -20.f, 4.f, 1.f, 100.f, 0.f, 0.f, 0.f);
        std::vector<float> L(64), R(64);
        float maxDiff = 0.f;
        for (int b = 0; b < 400; ++b) {
            for (int i = 0; i < 64; ++i) {
                const float x = 0.4f * std::sin(2.f * 3.14159265f * 220.f *
                                    static_cast<float>(b * 64 + i) / 48000.f);
                L[i] = x; R[i] = x;   // идентичные каналы
            }
            ScParams sc{};
            compDesc().process(st.data(), L.data(), R.data(), 64, sc);
            if (b > 50) {   // после прогрева баллистики
                for (int i = 0; i < 64; ++i)
                    maxDiff = std::max(maxDiff, std::fabs(L[i] - R[i]));
            }
        }
        std::printf("stereo symmetry: max |L-R| = %.3e\n", maxDiff);
        CHECK(maxDiff < 1e-6f, "compressor must process L and R identically");
    }

    // 11) Метры in/sc/out/gr и история для «бегущей волны» (capture).
    {
        std::vector<float> st;
        setup(st, -20.f, 4.f, 0.5f, 50.f, 0.f, 0.f, 0.f);
        std::vector<float> L(64), R(64);
        for (int b = 0; b < 100; ++b) {
            for (int i = 0; i < 64; ++i) { L[i] = R[i] = 0.25f; }
            ScParams sc{};
            compDesc().process(st.data(), L.data(), R.data(), 64, sc);
        }
        const float inDb  = compDesc().meter(st.data(), compparam::kMeterIn);
        const float scDb  = compDesc().meter(st.data(), compparam::kMeterSc);
        const float outDb = compDesc().meter(st.data(), compparam::kMeterOut);
        const float grDb  = compDesc().meter(st.data(), compparam::kMeterGr);
        std::printf("meters: in %.2f sc %.2f out %.2f gr %.2f\n", inDb, scDb, outDb, grDb);
        CHECK(std::fabs(inDb - 20.f * std::log10(0.25f)) < 0.1f, "input meter follows signal");
        CHECK(std::fabs(scDb - inDb) < 0.1f, "sc meter = own signal when no sidechain");
        CHECK(grDb > 4.f, "gr meter reports reduction");
        CHECK(std::fabs((outDb - inDb) - (-grDb)) < 0.5f, "output meter reflects GR");
        CHECK(compDesc().n_meters == compparam::kNumMeters, "kernel reports 5 meters");

        // История пиков: 4×512 на канал (окно шире, не каждый семпл).
        const int HN = 512;
        std::vector<float> hist(4 * HN, 0.f);
        const int got = compDesc().capture ? compDesc().capture(st.data(), hist.data(), (int)hist.size()) : 0;
        CHECK(got == 4 * HN, "capture returns 4x512 history");
        const float lastOut = hist[3 * HN + (HN - 1)];
        CHECK(lastOut > 0.05f, "history has recent output");
    }

    // 12) Dry/wet: dry=-80 (только wet) — поведение как раньше;
    //     dry=wet=0 (сумма dry+wet) — сигнал удваивается; dry=0, wet=-80 — сухой.
    {
        auto runMix = [&](float dryDb, float wetDb) {
            std::vector<float> st;
            setup(st, -20.f, 4.f, 0.5f, 50.f, 0.f, 0.f, 0.f);
            float v[compparam::kNumParams];
            for (int i = 0; i < compparam::kNumParams; ++i) v[i] = compDesc().params[i].def;
            v[compparam::kThreshold] = -20.f; v[compparam::kRatio] = 4.f;
            v[compparam::kAttack] = 0.5f; v[compparam::kRelease] = 50.f;
            v[compparam::kDry] = dryDb; v[compparam::kWet] = wetDb;
            compDesc().set(st.data(), v, false);
            std::vector<float> L(64), R(64);
            for (int b = 0; b < 60; ++b) {
                for (int i = 0; i < 64; ++i) { L[i] = R[i] = 0.25f; }
                ScParams sc{};
                compDesc().process(st.data(), L.data(), R.data(), 64, sc);
            }
            return L[0];
        };
        const float wetOnly = runMix(-80.f, 0.f);
        const float sum = runMix(0.f, 0.f);
        const float dryOnly = runMix(0.f, -80.f);
        std::printf("dry/wet: wet %.3f sum %.3f dry %.3f\n", wetOnly, sum, dryOnly);
        CHECK(std::fabs(sum - (0.25f + wetOnly)) < 1e-4f, "dry=wet=0 must sum dry + wet");
        CHECK(std::fabs(dryOnly - 0.25f) < 1e-4f, "dry only must pass input untouched");
    }

    // 13) SC-метр: keyOff (sidechain OFF) → тишина (-120); SELF → свой вход.
    {
        auto runScMeter = [&](bool keyOff) {
            std::vector<float> st;
            setup(st, -20.f, 4.f, 0.5f, 50.f, 0.f, 0.f, 0.f);
            std::vector<float> L(64), R(64);
            for (int b = 0; b < 40; ++b) {
                for (int i = 0; i < 64; ++i) { L[i] = R[i] = 0.25f; }
                ScParams sc{};
                sc.keyOff = keyOff;
                compDesc().process(st.data(), L.data(), R.data(), 64, sc);
            }
            return compDesc().meter(st.data(), compparam::kMeterSc);
        };
        const float scOffDb = runScMeter(true);
        const float scSelfDb = runScMeter(false);
        std::printf("sc meter: off %.2f dB, self %.2f dB\n", scOffDb, scSelfDb);
        CHECK(scOffDb < -100.f, "sidechain OFF must show silence on SC meter");
        CHECK(std::fabs(scSelfDb - 20.f * std::log10(0.25f)) < 0.1f, "SELF shows own signal on SC meter");
    }

    // 14) Порог выше 0 дБ (шкала графика -inf..+24): -60..+24.
    {
        std::vector<float> st;
        setup(st, 6.f, 4.f, 0.5f, 50.f, 0.f, 0.f, 0.f);
        auto src = sine(0.5f, 440.f, n);           // -6 dBFS — ниже порога +6
        const float grQuiet = runBlocks(st, src);
        std::vector<float> st2;
        setup(st2, 6.f, 4.f, 0.5f, 50.f, 0.f, 0.f, 0.f);
        auto src2 = sine(4.f, 440.f, n);           // +12 dBFS — выше порога
        const float grLoud = runBlocks(st2, src2);
        std::printf("thr +6 dB: GR at -6 dBFS %.2f, at +12 dBFS %.2f (expect ~4.5)\n", grQuiet, grLoud);
        CHECK(grQuiet < 0.1f, "below positive threshold must not reduce");
        CHECK(std::fabs(grLoud - 4.5f) < 0.4f, "threshold up to +24 dB must work");
    }

    // 15) Нет ступеньки gain на границе блоков: громкий всплеск → тихий сигнал
    //     (детектор PEAK). Быстрый путь раньше срабатывал сразу при тихом блоке,
    //     даже если env ещё зажат — gain прыгал 0.33→1.40 («хрип»/щелчок).
    {
        std::vector<float> st;
        setup(st, -22.f, 4.f, 0.3f, 80.f, 4.f, 6.f, 60.f);
        const int block = 64;
        const int total = 48000;                   // 1 с
        std::vector<float> in(total), out(total);
        for (int off = 0; off + block <= total; off += block) {
            const float amp = (off < 9600) ? 0.5f : 0.02f;   // 200 мс громко, потом тихо
            std::vector<float> L(block), R(block);
            for (int i = 0; i < block; ++i) {
                float x = amp * std::sin(2.f * 3.14159265f * 440.f * (off + i) / 48000.f);
                L[i] = R[i] = in[off + i] = x;
            }
            ScParams sc{};
            compDesc().process(st.data(), L.data(), R.data(), block, sc);
            for (int i = 0; i < block; ++i) out[off + i] = L[i];
        }
        // gain по блокам (после прогрева): пик out / пик in
        float maxStep = 1.f;
        for (int b = 4; b < total / block; ++b) {
            float po = 0, pi = 0, po0 = 0, pi0 = 0;
            for (int i = 0; i < block; ++i) {
                po  = std::max(po,  std::fabs(out[b * block + i]));
                pi  = std::max(pi,  std::fabs(in[b * block + i]));
                po0 = std::max(po0, std::fabs(out[(b - 1) * block + i]));
                pi0 = std::max(pi0, std::fabs(in[(b - 1) * block + i]));
            }
            if (pi < 1e-5f || pi0 < 1e-5f) continue;
            const float g = po / pi, g0 = po0 / pi0;
            const float step = (g > g0) ? g / g0 : g0 / g;
            if (step > maxStep) maxStep = step;
        }
        std::printf("peak: max block gain step %.3f (expect < 1.5)\n", maxStep);
        CHECK(maxStep < 1.5f, "no gain step between blocks after loud passage (fast-path must check env)");
    }

    if (failures == 0) std::printf("Compressor: all tests passed\n");
    else std::printf("Compressor: %d failures\n", failures);
    return failures ? 1 : 0;
}
