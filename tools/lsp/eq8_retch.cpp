// Триггер: повторная установка ТОГО ЖЕ значения параметра (как при перетаскивании
// ручки по UI) — не должно менять звук. Проверяем, что выход до и после серии
// set() с теми же значениями идентичен до бита.
//
// Аргументы: eq8_retch [band] [gain_db] [lsp]
#include "dsp/EQ8.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace mixg;
using namespace mixg::dsp;

namespace {
const int N = 64;

double rms(const std::vector<float>& v) {
    double s = 0;
    for (float x : v) s += (double)x * x;
    return std::sqrt(s / (double)v.size());
}

// Прогнать синус f через ядро, собрать хвост выхода.
std::vector<float> runTone(void* st, double f, int blocks = 400) {
    const double w = 2 * M_PI * f / 48000.0;
    double ph = 0.0;
    std::vector<float> L(N), R(N), out;
    ScParams sc{};
    for (int blk = 0; blk < blocks; ++blk) {
        for (int i = 0; i < N; ++i) {
            L[i] = (float)(0.05 * std::sin(ph));
            ph += w;
            R[i] = L[i];
        }
        eq8Desc().process(st, L.data(), R.data(), N, sc);
        if (blk > 300) out.insert(out.end(), L.begin(), L.end());
    }
    return out;
}
} // namespace

int main(int argc, char** argv) {
    const int   band   = argc > 1 ? std::atoi(argv[1]) : 3;
    const float gainDb = argc > 2 ? (float)std::atof(argv[2]) : 12.0f;
    (void)argc; (void)argv;

    std::vector<float> st(eq8Desc().state_bytes, 0.0f);
    eq8Desc().init(st.data(), 48000);
    float v[eq8param::kNumParams];
    for (int i = 0; i < eq8param::kNumParams; ++i) v[i] = eq8Desc().params[i].def;
    const float f0 = v[band * eq8param::kStride + eq8param::kFreq];
    v[band * eq8param::kStride + eq8param::kGain] = gainDb;
    eq8Desc().set(st.data(), v, false);

    std::printf("полоса %d @ %.0f Гц, gain %+.1f дБ\n", band, f0, gainDb);

    // 1. Эталон: выход после установки gain.
    auto a = runTone(st.data(), f0);
    std::printf("эталон           : rms %.6f\n", rms(a));

    // 2. Повторный set() с ТЕМИ ЖЕ значениями — 200 раз (как drag ручки).
    for (int i = 0; i < 200; ++i) eq8Desc().set(st.data(), v, false);
    auto b = runTone(st.data(), f0);
    std::printf("после 200 set()  : rms %.6f  (%+.2f%%)\n",
                rms(b), 100.0 * (rms(b) / rms(a) - 1.0));

    // 3. Меняем gain на 12->6->12 (drag вниз-вверх), возвращаемся к 12.
    for (int i = 0; i < 50; ++i) {
        v[band * eq8param::kStride + eq8param::kGain] = 6.0f;
        eq8Desc().set(st.data(), v, false);
        runTone(st.data(), f0, 4);
        v[band * eq8param::kStride + eq8param::kGain] = gainDb;
        eq8Desc().set(st.data(), v, false);
        runTone(st.data(), f0, 4);
    }
    auto c = runTone(st.data(), f0);
    std::printf("после drag 50x   : rms %.6f  (%+.2f%%)\n",
                rms(c), 100.0 * (rms(c) / rms(a) - 1.0));

    // 4. Почётный контроль: gain реально сменился на 6 дБ?
    v[band * eq8param::kStride + eq8param::kGain] = 6.0f;
    eq8Desc().set(st.data(), v, false);
    auto d = runTone(st.data(), f0);
    std::printf("gain 6 дБ (ожид. x0.50): rms %.6f  (x%.3f)\n",
                rms(d), rms(d) / rms(a));
    return 0;
}
