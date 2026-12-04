// Триггер #2: проверяем Master-цикл Plan::run на уровнях выше nominal.
// Мастер: if (peak > 1) clip. Хотим понять: хрип при +gain полосы —
// это реальный клип мастера при входе ~0.3 (номинал -10 dBFS), или
// что-то ещё.
//
// Аргументы: eq8_clip [gain_db] [вход. амплитуда]
#include "dsp/EQ8.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace mixg;
using namespace mixg::dsp;

int main(int argc, char** argv) {
    const float gainDb = argc > 1 ? (float)std::atof(argv[1]) : 12.0f;
    const float inAmp  = argc > 2 ? (float)std::atof(argv[2]) : 0.3f;

    std::vector<float> st(eq8Desc().state_bytes, 0.0f);
    eq8Desc().init(st.data(), 48000);
    float v[eq8param::kNumParams];
    for (int i = 0; i < eq8param::kNumParams; ++i) v[i] = eq8Desc().params[i].def;
    v[3 * eq8param::kStride + eq8param::kFreq] = 1000.0f;
    v[3 * eq8param::kStride + eq8param::kGain] = gainDb;
    eq8Desc().set(st.data(), v, false);

    const int N = 64;
    const double w = 2 * M_PI * 1000.0 / 48000.0;
    double ph = 0.0;
    float peakIn = 0, peakOut = 0;
    int clips = 0;
    std::vector<float> L(N), R(N);
    ScParams sc{};
    for (int blk = 0; blk < 900; ++blk) {
        for (int i = 0; i < N; ++i) {
            L[i] = (float)(inAmp * std::sin(ph));
            ph += w;
            R[i] = L[i];
            if (std::fabs(L[i]) > peakIn) peakIn = std::fabs(L[i]);
        }
        eq8Desc().process(st.data(), L.data(), R.data(), N, sc);
        for (int i = 0; i < N; ++i) {
            if (std::fabs(L[i]) > peakOut) peakOut = std::fabs(L[i]);
            if (std::fabs(L[i]) > 1.0f) ++clips;
        }
    }
    std::printf("вход %.3f ампл (%.1f dBFS), gain %+.1f дБ\n",
                inAmp, 20 * std::log10(inAmp), gainDb);
    std::printf("выход EQ8: пик %.4f (%.1f dBFS), сэмплов > 1.0: %d\n",
                peakOut, 20 * std::log10(std::max(peakOut, 1e-12f)), clips);
    std::printf("мастер-клип начнётся: %s\n", clips > 0 ? "ДА — жёсткий clamp" : "нет");
    return 0;
}
