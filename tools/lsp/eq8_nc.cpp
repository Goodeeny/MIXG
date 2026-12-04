// Шумовой кросскорреляционный тест ядра EQ8.
//
// Идея: подаём БЕЛЫЙ ШУМ и считаем нормированную взаимную корреляцию
// r(d) = <x[t]·y[t+d]> / sqrt(<x²><y²>) на лагах d = 0..64.
//
// Для ЛИНЕЙНОЙ системы любой мощности/насыщения (кроме клиппинга по
// модулю) максимум |r| близок к 1, а форма |r(d)| — гладкая (это
// реверс-АЧХ фильтра). Для НЕЛИНЕЙНОСТИ появляется характерный чётный
// горб при d>0: x(t)·y(t+d) с нечётной гармоникой даёт корреляцию на
// половине периода, которой нет у линейной системы.
//
// Это гораздо чувствительнее на реальном сигнале, чем синус: шум
// засвечивает все частоты, а короткая длина даёт мелкие лаги.
//
// Аргументы: eq8_nc [gain_db] [dyn] [amp]
#include "dsp/EQ8.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

using namespace mixg;
using namespace mixg::dsp;

namespace {
const int N = 64;

float rms(const std::vector<float>& v) {
    double s = 0;
    for (float x : v) s += (double)x * x;
    return (float)std::sqrt(s / (double)v.size());
}
} // namespace

int main(int argc, char** argv) {
    const float gainDb = argc > 1 ? (float)std::atof(argv[1]) : 12.0f;
    const int   dyn    = argc > 2 ? std::atoi(argv[2]) : 0;
    const float amp    = argc > 3 ? (float)std::atof(argv[3]) : 0.1f;

    std::vector<float> st(eq8Desc().state_bytes, 0.0f);
    eq8Desc().init(st.data(), 48000);
    float v[eq8param::kNumParams];
    for (int i = 0; i < eq8param::kNumParams; ++i) v[i] = eq8Desc().params[i].def;
    v[3 * eq8param::kStride + eq8param::kFreq] = 1000.0f;
    v[3 * eq8param::kStride + eq8param::kGain] = gainDb;
    if (dyn) {
        const int b = eq8param::kDynBase;
        v[b + eq8param::kDGain]    = 12.0f;
        v[b + eq8param::kDEnabled] = 1.0f;
        v[b + eq8param::kDThr]     = -30.0f;
        v[b + eq8param::kDRatio]   = 4.0f;
        v[b + eq8param::kDRange]   = 24.0f;
    }
    eq8Desc().set(st.data(), v, false);

    // Прогрев на шуме, чтобы фильтр вышел из переходного процесса.
    std::vector<float> L(N), R(N);
    std::mt19937 rng(12345);
    std::uniform_real_distribution<float> U(-1.f, 1.f);
    ScParams sc{};
    for (int blk = 0; blk < 400; ++blk) {
        for (int i = 0; i < N; ++i) { L[i] = amp * U(rng); R[i] = amp * U(rng); }
        eq8Desc().process(st.data(), L.data(), R.data(), N, sc);
    }

    // Собираем длинный выход.
    std::vector<float> x, y;
    for (int blk = 0; blk < 64; ++blk) {
        for (int i = 0; i < N; ++i) x.push_back(L[i]); // хвост прогрева — затравка
        for (int i = 0; i < N; ++i) { L[i] = amp * U(rng); R[i] = amp * U(rng); }
        std::vector<float> xin(L.begin(), L.end());
        x.insert(x.end(), xin.begin(), xin.end());
        eq8Desc().process(st.data(), L.data(), R.data(), N, sc);
        y.insert(y.end(), L.begin(), L.end());
    }
    // x длиннее y: выравниваем по концам.
    const size_t ny = y.size();
    const size_t off = x.size() - ny;
    const float xyRms = rms(x) * rms(y);
    std::printf("gain %+.1f дБ, dyn=%d, вход %.3f, rms отн. вх/вых: %.2f\n",
                gainDb, dyn, amp, rms(y) / rms(x));

    for (int d = 0; d <= 48; d += 8) {
        double num = 0;
        for (size_t t = off; t + d < x.size(); ++t)
            num += (double)x[t] * y[t + d - off];
        const double r = num / (double)(ny - d) / xyRms;
        // Показатель «паразитной нечётной гармонники»: |r| на ненулевом лаге.
        std::printf("  r(%2d) = %+.5f%s\n", d, r, d ? "  <-- проверка" : "");
    }
    return 0;
}
