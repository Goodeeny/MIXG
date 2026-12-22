// MIX.G — полноценная проверка sidechain у компрессора и гейта.
//
// Что проверяется (раньше не было):
//   1. SC активен: ключ громкий → сжатие/закрытие, сигнал сам по себе не важен.
//   2. SC активен: ключ тихий → прозрачно, даже если основной сигнал громкий.
//   3. SC-фильтр ключа (keyMode = BP/LP/HP) реально фильтрует ключ:
//      шум/тон с частотой вне полосы не открывает.
//   4. SC выключен (active = false) → работает основной сигнал.
#include "dsp/Compressor.h"
#include "dsp/Gate.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace mixg;
using namespace mixg::dsp;

static int failures = 0;
#define CHECK(c, m) do { if (!(c)) { std::printf("FAIL: %s\n", m); ++failures; } } while (0)

static std::vector<float> tone(float amp, float freq, int n) {
    std::vector<float> v(n);
    for (int i = 0; i < n; ++i)
        v[i] = amp * std::sin(2.f * 3.14159265f * freq * i / 48000.f);
    return v;
}

// Прогнать компрессор блоками, вернуть GR (dB) на последнем блоке.
static float compGr(std::vector<float>& st, const std::vector<float>& main,
                    const std::vector<float>* key, int km, float kf, float kq) {
    const int B = 64;
    std::vector<float> L(B), R(B);
    float gr = 0.f;
    for (size_t off = 0; off + B <= main.size(); off += B) {
        for (int i = 0; i < B; ++i) { L[i] = main[off + i]; R[i] = L[i]; }
        ScParams sc{};
        if (key) {
            sc.buffer = key->data() + off;
            sc.frames = B;
            sc.active = true;
            sc.keyMode = km;
            sc.keyFreq = kf;
            sc.keyQ = kq;
        }
        compDesc().process(st.data(), L.data(), R.data(), B, sc);
        gr = compDesc().meter(st.data(), compparam::kMeterGr);
    }
    return gr;
}

static float gateGr(std::vector<float>& st, const std::vector<float>& main,
                    const std::vector<float>* key, int km, float kf, float kq) {
    const int B = 64;
    std::vector<float> L(B), R(B);
    float gr = 0.f;
    for (size_t off = 0; off + B <= main.size(); off += B) {
        for (int i = 0; i < B; ++i) { L[i] = main[off + i]; R[i] = L[i]; }
        ScParams sc{};
        if (key) {
            sc.buffer = key->data() + off;
            sc.frames = B;
            sc.active = true;
            sc.keyMode = km;
            sc.keyFreq = kf;
            sc.keyQ = kq;
        }
        gateDesc().process(st.data(), L.data(), R.data(), B, sc);
        gr = gateDesc().meter(st.data(), gateparam::kMeterGr);
    }
    return gr;
}

static void setupComp(std::vector<float>& st) {
    st.assign((compDesc().state_bytes + 3) / 4, 0.f);
    compDesc().init(st.data(), 48000);
    float v[compparam::kNumParams];
    for (int i = 0; i < compparam::kNumParams; ++i) v[i] = compDesc().params[i].def;
    v[compparam::kThreshold] = -20.f; v[compparam::kRatio] = 4.f;
    v[compparam::kAttack] = 1.f; v[compparam::kRelease] = 100.f;
    compDesc().set(st.data(), v, false);
}

static void setupGate(std::vector<float>& st) {
    st.assign((gateDesc().state_bytes + 3) / 4, 0.f);
    gateDesc().init(st.data(), 48000);
    float v[gateparam::kNumParams];
    for (int i = 0; i < gateparam::kNumParams; ++i) v[i] = gateDesc().params[i].def;
    v[0] = -20.f;  // threshold
    gateDesc().set(st.data(), v, false);
}

int main() {
    const int N = 96000;

    // --- Компрессор ---
    {
        // 1. Тихий основной + громкий ключ → должен сжимать.
        std::vector<float> st; setupComp(st);
        auto quiet = tone(0.001f, 440.f, N);
        auto loud  = tone(0.5f, 440.f, N);
        const float gr = compGr(st, quiet, &loud, 0, 0, 0);
        std::printf("comp SC: quiet main + loud key -> GR %.2f dB\n", gr);
        CHECK(gr > 3.f, "SC must compress on loud key despite quiet main");
    }
    {
        // 2. Громкий основной + тихий ключ → прозрачно.
        std::vector<float> st; setupComp(st);
        auto loudMain = tone(0.5f, 440.f, N);
        auto quietKey = tone(0.001f, 440.f, N);
        const float gr = compGr(st, loudMain, &quietKey, 0, 0, 0);
        std::printf("comp SC: loud main + quiet key -> GR %.2f dB\n", gr);
        CHECK(gr < 1.f, "SC must ignore loud main when key is quiet");
    }
    {
        // 3. SC-фильтр BP: ключ на 4 кГц, фильтр на 1 кГц → не пропускает.
        std::vector<float> st; setupComp(st);
        auto quiet = tone(0.001f, 440.f, N);
        auto farKey = tone(0.5f, 4000.f, N);
        const float grBp = compGr(st, quiet, &farKey, 1 /*BP*/, 1000.f, 3.0f);
        std::vector<float> st2; setupComp(st2);
        auto nearKey = tone(0.5f, 1000.f, N);
        const float grNear = compGr(st2, quiet, &nearKey, 1, 1000.f, 3.0f);
        std::printf("comp SC filter BP@1k q=3: key 4k -> GR %.2f dB, key 1k -> GR %.2f dB\n",
                    grBp, grNear);
        CHECK(grNear > grBp + 5.f, "BP filter must reject out-of-band key");
        CHECK(grBp < 1.f, "BP-rejected key must not compress");
    }
    {
        // 4. SC выключен → работает основной сигнал.
        std::vector<float> st; setupComp(st);
        auto loudMain = tone(0.5f, 440.f, N);
        const float gr = compGr(st, loudMain, nullptr, 0, 0, 0);
        std::printf("comp no SC: loud main -> GR %.2f dB\n", gr);
        CHECK(gr > 3.f, "without SC main signal drives compression");
    }

    // --- Гейт ---
    {
        // 1. Громкий основной + тихий ключ → закрыт.
        std::vector<float> st; setupGate(st);
        auto loudMain = std::vector<float>(N, 0.5f);
        auto quietKey = tone(0.0005f, 440.f, N);
        const float gr = gateGr(st, loudMain, &quietKey, 0, 0, 0);
        std::printf("gate SC: loud main + quiet key -> GR %.1f dB\n", gr);
        CHECK(gr < -40.f, "SC quiet key must close gate");
    }
    {
        // 2. Тихий основной + громкий ключ → открыт.
        std::vector<float> st; setupGate(st);
        auto quietMain = std::vector<float>(N, 0.001f);
        auto loudKey = tone(0.5f, 440.f, N);
        const float gr = gateGr(st, quietMain, &loudKey, 0, 0, 0);
        std::printf("gate SC: quiet main + loud key -> GR %.1f dB\n", gr);
        CHECK(gr > -3.f, "SC loud key must open gate");
    }
    {
        // 3. SC-фильтр HP@2кГц: низкий ключ (100 Гц) отфильтрован → гейт
        //    закрыт; высокий (8 кГц) проходит → гейт открыт.
        std::vector<float> st; setupGate(st);
        auto quietMain = std::vector<float>(N, 0.001f);
        auto lowKey = tone(0.5f, 100.f, N);
        const float grHp = gateGr(st, quietMain, &lowKey, 3 /*HP*/, 2000.f, 0.7f);
        std::vector<float> st2; setupGate(st2);
        auto hiKey = tone(0.5f, 8000.f, N);
        const float grHi = gateGr(st2, quietMain, &hiKey, 3, 2000.f, 0.7f);
        std::printf("gate SC filter HP@2k: key 100Hz -> GR %.1f dB, key 8kHz -> GR %.1f dB\n",
                    grHp, grHi);
        CHECK(grHi > grHp + 30.f, "HP filter must reject low-frequency key");
        CHECK(grHi > -3.f,    "HP-passed key must open gate");
        CHECK(grHp < -40.f,   "HP-rejected key must leave gate closed");
    }

    {
        // 4. SC gain (dB): ключ громкий, но с отрицательным gain → не должен
        //    сжимать (раньше scGain игнорировался). Прогоняем компрессор с
        //    одним и тем же ключом, меняя только keyGain.
        const int B = 64;
        auto runGain = [&](float keyGainLin) {
            std::vector<float> st;
            st.assign((compDesc().state_bytes + sizeof(float) - 1) / sizeof(float), 0.f);
            compDesc().init(st.data(), 48000);
            float v[compparam::kNumParams];
            for (int i = 0; i < compparam::kNumParams; ++i) v[i] = compDesc().params[i].def;
            v[compparam::kThreshold] = -30.f; v[compparam::kRatio] = 8.f;
            v[compparam::kAttack] = 1.f; v[compparam::kRelease] = 50.f;
            compDesc().set(st.data(), v, false);
            auto loudKey = tone(0.5f, 440.f, N);
            auto main = tone(0.05f, 300.f, N);
            std::vector<float> L(B), R(B);
            float gr = 0.f;
            for (size_t off = 0; off + B <= main.size(); off += B) {
                for (int i = 0; i < B; ++i) { L[i] = main[off + i]; R[i] = L[i]; }
                ScParams sc{};
                sc.buffer = loudKey.data() + off;
                sc.frames = B;
                sc.active = true;
                sc.keyGain = keyGainLin;
                compDesc().process(st.data(), L.data(), R.data(), B, sc);
                gr = compDesc().meter(st.data(), compparam::kMeterGr);
            }
            compDesc().destroy(st.data());
            return gr;
        };
        const float grUnity = runGain(1.0f);          // ключ как есть → сильное сжатие
        const float grCut   = runGain(0.003f);        // −50 дБ → почти без сжатия
        std::printf("SC gain: unity GR %.1f dB, -50dB GR %.1f dB\n", grUnity, grCut);
        CHECK(grUnity > 5.f, "loud key at unity gain must compress");
        CHECK(grCut < grUnity * 0.5f, "key gain must scale detection (scGain was ignored before)");
    }

    if (failures == 0) std::printf("SC: all tests passed\n");
    else std::printf("SC: %d failures\n", failures);
    return failures ? 1 : 0;
}
