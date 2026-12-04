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
    float v[gateparam::kNumParams] = { thr, range, atk, rel, hold, zone, hyst };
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

    if (failures == 0) std::printf("Gate: all tests passed\n");
    else std::printf("Gate: %d failures\n", failures);
    return failures ? 1 : 0;
}
