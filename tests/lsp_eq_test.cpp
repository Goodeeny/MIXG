// Тест LSP Parametric EQ x16: измеряем реальное усиление биквада на синусе.
// Проверяем, что +12 дБ пика на 1 кГц реально поднимает амплитуду синуса 1 кГц.
#include "dsp/Kernel.h"
#include "dsp/LspEq.h"

#include <cmath>
#include <cstdio>
#include <cstring>

using namespace mixg;

static int fails = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("FAIL: %s\n", msg); ++fails; } \
                              else std::printf("ok: %s\n", msg); } while (0)

int main() {
    const KernelDesc* d = dsp::lspEqDesc();
    if (!d) { std::printf("SKIP: LSP DSP не собран\n"); return 0; }

    alignas(16) unsigned char mem[4096];
    std::memset(mem, 0, sizeof(mem));
    void* st = mem;
    CHECK(d->init(st, 48000), "init");

    // Все полосы — тип 0 (off), gain 0; band0 = peaking +12 dB @ 1 kHz Q=1.
    float v[128];
    for (int i = 0; i < d->n_params; ++i) v[i] = d->params[i].def;
    // индексы: band(b,f)=b*4+f → band0: 0=type,1=freq,2=gain,3=q
    v[dsp::lspeqparam::band(0, dsp::lspeqparam::BF_TYPE)] = 1.f;    // peak
    v[dsp::lspeqparam::band(0, dsp::lspeqparam::BF_FREQ)] = 1000.f;
    v[dsp::lspeqparam::band(0, dsp::lspeqparam::BF_GAIN)] = 12.f;
    v[dsp::lspeqparam::band(0, dsp::lspeqparam::BF_Q)]    = 1.f;
    d->set(st, v, false);

    // Синус 1 кГц, 2 блока по 4096 (у kernel cap=4096).
    const int N = 4096;
    static float L[N], R[N];
    const double w = 2.0 * M_PI * 1000.0 / 48000.0;
    // Прогреем фильтр (biquad переходный процесс) — 4 блока, мерим 5-й.
    auto run = [&](double phase0) {
        for (int i = 0; i < N; ++i) { float x = std::sin(w * (phase0 + i)); L[i] = R[i] = x; }
        ScParams sc{};
        d->process(st, L, R, static_cast<PFrames>(N), sc);
    };
    for (int b = 0; b < 4; ++b) run(b * N);
    // Меряем амплитуду на прогретом блоке.
    run(4 * N);
    float peak = 0.f;
    for (int i = N / 2; i < N; ++i) peak = std::max(peak, std::fabs(L[i]));
    const float gainDb = 20.f * std::log10(peak);
    std::printf("amp@1kHz: %.3f (%.1f dB)\n", peak, gainDb);

    // Ожидаем ~+12 дБ (peak ~3.98). Допуск ±1.5 дБ (Q-переходный, прогрев).
    CHECK(gainDb > 10.0f && gainDb < 13.5f, "peak +12dB на 1 кГц (аудио)");

    // Проверим, что на 100 Гц эффект минимален: тот же тон 100 Гц.
    const double w2 = 2.0 * M_PI * 100.0 / 48000.0;
    auto run2 = [&](double phase0) {
        for (int i = 0; i < N; ++i) { float x = std::sin(w2 * (phase0 + i)); L[i] = R[i] = x; }
        ScParams sc{};
        d->process(st, L, R, static_cast<PFrames>(N), sc);
    };
    d->reset(st);
    for (int b = 0; b < 4; ++b) run2(b * N);
    run2(4 * N);
    float peak2 = 0.f;
    for (int i = N / 2; i < N; ++i) peak2 = std::max(peak2, std::fabs(L[i]));
    const float gain2Db = 20.f * std::log10(peak2);
    std::printf("amp@100Hz: %.3f (%.1f dB)\n", peak2, gain2Db);
    CHECK(std::fabs(gain2Db) < 1.0f, "100 Гц почти не меняется (|gain|<1dB)");

    d->destroy(st);
    std::printf(fails ? "FAILED %d\n" : "ALL OK\n", fails);
    return fails ? 1 : 0;
}
