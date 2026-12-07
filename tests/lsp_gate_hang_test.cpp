// Регрессия: зависание LSP Gate при неверных (перевёрнутых) порогах.
//
// Внутренний Gate::process() разбивает поток по пересечению knee-порогов двух
// кривых. Если close-порог ВЫШЕ open-порога, диапазоны перекрываются и при
// огибающей в зоне перекрытия цикл не продвигается — RT-поток вешается на 100%.
// Наше ядро обязано это отсечь (close<=open, knee без пересечения), чтобы
// process() всегда завершался. Тест гоняет «враждебные» параметры и проверяет,
// что обработка заканчивается (иначе ctest упадёт по таймауту).
#include "dsp/Kernel.h"
#include "dsp/LspGate.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <algorithm>

using namespace mixg;

int main() {
    const KernelDesc* d = dsp::lspGateDesc();
    if (!d) { std::printf("SKIP: LSP DSP не собран\n"); return 0; }

    alignas(16) unsigned char mem[4096];
    std::memset(mem, 0, sizeof(mem));
    void* st = mem;
    if (!d->init(st, 48000)) { std::printf("FAIL init\n"); return 1; }

    float v[64];
    for (int i = 0; i < d->n_params; ++i) v[i] = d->params[i].def;
    static float L[64], R[64];
    const auto BF = dsp::lspgateparam::kThreshold;

    // Гоняем огибающую через зону потенциального перекрытия, меняя «враждебные»
    // параметры каждый блок (как при быстром вращении ручек).
    for (int b = 0; b < 20000; ++b) {
        if (b % 3 == 0) {
            // open threshold и close(hyst) — В ПЕРЕВЁРНУТОМ порядке специально.
            v[BF + 0] = -60.f + (b % 60);            // open
            v[BF + 1] = -60.f + (b % 40);            // zone
            v[BF + 2] = -12.f + (b % 30);            // hyst (может быть > open!)
            v[BF + 3] = -6.f + (b % 20);             // hyst zone
            v[BF + 4] = -72.f + (b % 70);            // reduction
            v[BF + 5] = (b % 100) / 100.f;           // attack
            v[BF + 6] = (b % 100) / 100.f;           // release
            v[BF + 7] = (b % 100) / 100.f;           // hold
        }
        d->set(st, v, false);
        // Амплитуда гуляет вокруг порогов, чтобы envelope попадал в колено.
        const float amp = 0.09f + 0.03f * std::sin(2 * M_PI * (b % 500) / 500.f);
        for (int i = 0; i < 64; ++i) {
            L[i] = R[i] = amp * std::sin(2 * M_PI * 440.0 * (b * 64 + i) / 48000.0);
        }
        ScParams sc{};
        d->processMono(st, L, 64, sc);
    }
    d->destroy(st);
    std::printf("OK: нет зависания (20000 блоков, враждебные пороги)\n");
    return 0;
}
