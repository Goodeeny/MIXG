// MIX.G — проверка EQ8: статические полосы + динамическая полоса.
#include "dsp/EQ8.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace mixg;
using namespace mixg::dsp;

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("FAIL: %s\n", msg); ++failures; } } while (0)

static void testFlat() {
    // Без изменений: все полосы enabled, gain = 0 (peak) -> тождество.
    std::vector<float> st(eq8Desc().state_bytes);
    eq8Desc().init(st.data(), 48000);

    std::vector<float> L(256), R(256), L0(256), R0(256);
    for (int i = 0; i < 256; ++i) { L[i] = std::sin(0.1f * i) * 0.5f; R[i] = L[i]; }
    L0 = L; R0 = R;

    ScParams sc{};
    eq8Desc().process(st.data(), L.data(), R.data(), 256, sc);

    float maxErr = 0.f;
    for (int i = 0; i < 256; ++i) {
        maxErr = std::max(maxErr, std::fabs(L[i] - L0[i]));
        maxErr = std::max(maxErr, std::fabs(R[i] - R0[i]));
    }
    CHECK(maxErr < 1e-6f, "EQ8 flat must be identity");
    std::printf("EQ8 flat: max err %.3e\n", maxErr);
}

static void testPeak() {
    std::vector<float> st(eq8Desc().state_bytes);
    eq8Desc().init(st.data(), 48000);

    // Полоса 1: peak 1 кГц, +6 дБ, Q 1.
    float vals[eq8param::kNumParams];
    for (int p = 0; p < eq8param::kNumParams; ++p) vals[p] = eq8Desc().params[p].def;
    vals[0] = 1000.f; vals[1] = 6.f; vals[2] = 1.f;
    vals[3] = eq8param::kTPeak; vals[4] = 1.f;
    // Остальные полосы выключим.
    for (int b = 1; b < eq8param::kBands; ++b) vals[b * eq8param::kStride + eq8param::kEnabled] = 0.f;
    eq8Desc().set(st.data(), vals, false);

    // Синус 1 кГц — усиление ~+6 дБ.
    const int n = 48000;
    std::vector<float> L(n), R(n);
    for (int i = 0; i < n; ++i) { L[i] = 0.25f * std::sin(2.f * 3.14159265f * 1000.f * i / 48000.f); R[i] = L[i]; }
    ScParams sc{};
    // прогреваем фильтр
    eq8Desc().process(st.data(), L.data(), R.data(), n, sc);

    float peak = 0.f;
    for (int i = 40000; i < n; ++i) peak = std::max(peak, std::fabs(L[i]));
    const float expect = 0.25f * std::pow(10.f, 6.f / 20.f);
    const float err = std::fabs(peak - expect) / expect;
    std::printf("EQ8 peak +6dB: got %.4f expect %.4f (err %.2f%%)\n", peak, expect, 100.f * err);
    CHECK(err < 0.02f, "EQ8 peak response");
}

static void testDyn() {
    std::vector<float> st(eq8Desc().state_bytes);
    eq8Desc().init(st.data(), 48000);

    float vals[eq8param::kNumParams];
    for (int p = 0; p < eq8param::kNumParams; ++p) vals[p] = eq8Desc().params[p].def;
    // Статические полосы выключены.
    for (int b = 0; b < eq8param::kBands; ++b) vals[b * eq8param::kStride + eq8param::kEnabled] = 0.f;
    // Динамика: 1 кГц, gain 0, порог -30 дБ, ratio 4, range 12.
    vals[48 + eq8param::kDFreq]     = 1000.f;
    vals[48 + eq8param::kDGain]     = 0.f;
    vals[48 + eq8param::kDQ]        = 1.f;
    vals[48 + eq8param::kDEnabled]  = 1.f;
    vals[48 + eq8param::kDThr]      = -30.f;
    vals[48 + eq8param::kDRatio]    = 4.f;
    vals[48 + eq8param::kDRange]    = 12.f;
    vals[48 + eq8param::kDAtk]      = 1.f;
    vals[48 + eq8param::kDRel]      = 50.f;
    vals[48 + eq8param::kDHold]     = 0.f;
    eq8Desc().set(st.data(), vals, false);

    // Громкий синус 1 кГц (-6 дБ) должен подавляться (GR < 0).
    const int n = 48000;
    std::vector<float> L(n), R(n);
    for (int i = 0; i < n; ++i) { L[i] = 0.5f * std::sin(2.f * 3.14159265f * 1000.f * i / 48000.f); R[i] = L[i]; }
    ScParams sc{};
    eq8Desc().process(st.data(), L.data(), R.data(), n, sc);

    const float gr = eq8Desc().meter(st.data(), eq8param::kMeterGr);
    std::printf("EQ8 dyn: GR %.2f dB (expect < 0)\n", gr);
    CHECK(gr < -0.5f, "EQ8 dynamic band must reduce gain on loud signal");
}

// Отклик каскада EQ8 на cинус заданной частоты/амплитуды (дБ).
// Подаём блоками по 64 — как реальный движок (warm-up полос — по блокам).
static float sineResp(std::vector<float>& st, float freq, float amp = 0.25f) {
    const int n = 48000;   // 1 с
    std::vector<float> L(n), R(n);
    for (int i = 0; i < n; ++i) {
        L[i] = amp * std::sin(2.f * 3.14159265f * freq * i / 48000.f);
        R[i] = L[i];
    }
    ScParams sc{};
    for (int k = 0; k < n; k += 64)
        eq8Desc().process(st.data(), L.data() + k, R.data() + k, 64, sc);
    float pk = 0.f;
    for (int i = n - 2000; i < n; ++i) pk = std::max(pk, std::fabs(L[i]));
    return 20.f * std::log10((pk + 1e-12f) / amp);
}

static void fillDefaults(std::vector<float>& st, float* vals) {
    st.assign(eq8Desc().state_bytes, 0.f);
    eq8Desc().init(st.data(), 48000);
    for (int p = 0; p < eq8param::kNumParams; ++p) vals[p] = eq8Desc().params[p].def;
    for (int b = 0; b < eq8param::kBands; ++b) vals[b * eq8param::kStride + eq8param::kEnabled] = 0.f;
}

// Диапазон Gain — ±24 дБ (раньше ±36; вернули ±24).
static void testGainRange() {
    float vals[eq8param::kNumParams];
    std::vector<float> st;
    fillDefaults(st, vals);
    vals[0] = 1000.f; vals[1] = -24.f; vals[2] = 1.f; vals[3] = eq8param::kTPeak; vals[4] = 1.f;
    eq8Desc().set(st.data(), vals, false);
    const float db = sineResp(st, 1000.f);
    std::printf("EQ8 gain -24: %.2f dB\n", db);
    CHECK(std::fabs(db + 24.f) < 1.0f, "EQ8 gain must reach -24 dB");
    // Попытка выйти за предел — клампится в ±24.
    vals[1] = 36.f;
    eq8Desc().set(st.data(), vals, false);
    const float dbHi = sineResp(st, 1000.f);
    std::printf("EQ8 gain +36 (clamped): %.2f dB\n", dbHi);
    CHECK(std::fabs(dbHi - 24.f) < 1.0f, "EQ8 gain must be clamped to +24 dB");
}

// Крутизна HP/LP: 12 / 24 / 36 дБ/окт (order 0/1/2; октава ниже среза — эти дБ).
static void testCutOrders() {
    const float expect[3] = { -12.f, -24.f, -36.f };
    for (int ord = 0; ord < 3; ++ord) {
        float vals[eq8param::kNumParams];
        std::vector<float> st;
        fillDefaults(st, vals);
        vals[0] = 1000.f; vals[2] = 0.7f; vals[3] = eq8param::kTHighPass;
        vals[4] = 1.f; vals[5] = static_cast<float>(ord);
        eq8Desc().set(st.data(), vals, false);
        const float db = sineResp(st, 500.f);
        std::printf("EQ8 HP ord=%d @500Hz: %.2f dB (expect %.0f)\n", ord, db, expect[ord]);
        CHECK(std::fabs(db - expect[ord]) < 3.0f, "EQ8 HP order response");
    }
}

// Ключ OFF (ScParams::keyOff): динамика не срабатывает, остаётся статика.
static void testDynKeyOff() {
    float vals[eq8param::kNumParams];
    std::vector<float> st;
    fillDefaults(st, vals);
    vals[48 + eq8param::kDFreq] = 1000.f; vals[48 + eq8param::kDGain] = 0.f;
    vals[48 + eq8param::kDQ] = 1.f; vals[48 + eq8param::kDEnabled] = 1.f;
    vals[48 + eq8param::kDThr] = -30.f; vals[48 + eq8param::kDRatio] = 4.f;
    vals[48 + eq8param::kDRange] = 12.f; vals[48 + eq8param::kDAtk] = 1.f;
    vals[48 + eq8param::kDRel] = 50.f; vals[48 + eq8param::kDHold] = 0.f;
    eq8Desc().set(st.data(), vals, false);
    const int n = 48000;
    std::vector<float> L(n), R(n);
    for (int i = 0; i < n; ++i) L[i] = R[i] = 0.5f * std::sin(2.f * 3.14159265f * 1000.f * i / 48000.f);
    ScParams sc{}; sc.keyOff = true;
    for (int k = 0; k < n; k += 64) eq8Desc().process(st.data(), L.data() + k, R.data() + k, 64, sc);
    const float gr = eq8Desc().meter(st.data(), eq8param::kMeterGr);
    std::printf("EQ8 dyn keyOff: GR %.2f dB (expect 0)\n", gr);
    CHECK(std::fabs(gr) < 0.01f, "EQ8 key OFF must disable dynamics");
}

int main() {
    testFlat();
    testPeak();
    testDyn();
    testGainRange();
    testCutOrders();
    testDynKeyOff();
    if (failures == 0) std::printf("EQ8: all tests passed\n");
    else std::printf("EQ8: %d failures\n", failures);
    return failures ? 1 : 0;
}
