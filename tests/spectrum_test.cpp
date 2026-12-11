// MIX.G — проверка SpectrumAnalyzer: сигнал → FFT → пик на ожидаемой частоте.
//
// Живёт без аудиоустройства: pushBlock/push + update + read.
#include "core/Spectrum.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace mixg;

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("FAIL: %s\n", msg); ++failures; } } while (0)

int main() {
    SpectrumAnalyzer sa;
    if (!sa.init(48000)) {
        std::printf("Spectrum: LSP недоступен — пропуск\n");
        return 0;
    }

    constexpr int kSr = 48000;
    constexpr float kPi = 3.14159265f;

    // Подаём непрерывный синус 1000 Гц блоками по 64.
    // update() зовём периодически — как control-loop, а не один раз в конце:
    // Analyzer потоковый и раскручивает окно по мере поступления сэмплов.
    auto feed = [&](float freq, float amp, int blocks) {
        std::vector<float> b(64);
        static double phase = 0.0;
        for (int k = 0; k < blocks; ++k) {
            for (int i = 0; i < 64; ++i) {
                b[i] = amp * std::sin(static_cast<float>(phase));
                phase += 2.0 * kPi * freq / kSr;
                if (phase > 2.0 * kPi) phase -= 2.0 * kPi;
            }
            sa.master().pushBlock(b.data(), 64);
            if ((k % 3) == 0) sa.master().update();
        }
        sa.master().update();
    };

    // Кормим достаточно блоков, чтобы кольцо заполнилось (fftSize*4 = 8192).
    feed(1000.0f, 0.5f, 300);

    float bins[kSpectrumBins];
    const int n = sa.master().read(bins, kSpectrumBins);
    CHECK(n == kSpectrumBins, "read returns full bin set");

    // Ищем пик на лог-сетке 20 Гц…20 кГц.
    int peak = 0;
    for (int i = 1; i < n; ++i) if (bins[i] > bins[peak]) peak = i;

    // Частота точки пика: лог-шкала.
    const float lo = sa.freqLow(), hi = sa.freqHigh();
    const float fPeak = lo * std::pow(hi / lo, static_cast<float>(peak) / (n - 1));
    std::printf("spectrum: peak bin %d ≈ %.0f Hz at %.1f dB\n", peak, fPeak, bins[peak]);

    CHECK(fPeak > 700.0f && fPeak < 1400.0f, "peak must be near 1000 Hz");
    CHECK(bins[peak] > -40.0f, "peak level sane for 0.5 amplitude");

    // Тишина: уровни должны упасть.
    std::vector<float> z(64, 0.0f);
    for (int k = 0; k < 400; ++k) {
        sa.master().pushBlock(z.data(), 64);
        if ((k % 3) == 0) sa.master().update();
    }
    sa.master().update();
    sa.master().read(bins, kSpectrumBins);
    int peak2 = 0;
    for (int i = 1; i < n; ++i) if (bins[i] > bins[peak2]) peak2 = i;
    std::printf("spectrum after silence: peak %.1f dB\n", bins[peak2]);
    CHECK(bins[peak2] < -60.0f, "silence must drop spectrum level");


    // Тап-анализатор (спектр эквалайзера) — тот же потоковый принцип,
    // но отдельный вход. Подаём 400 Гц и проверяем, что мастер не загрязнён.
    {
        SpectrumTap& tp = sa.tap();
        CHECK(tp.ready(), "tap analyzer ready");
        std::vector<float> b(64);
        double ph = 0.0;
        for (int k = 0; k < 400; ++k) {
            for (int i = 0; i < 64; ++i) { b[i] = 0.5f * (float)std::sin(ph); ph += 2 * kPi * 400.0 / kSr; }
            tp.pushBlock(b.data(), 64);
            if ((k % 3) == 0) tp.update();
        }
        tp.update();
        float tb[kSpectrumBins]; int tn = tp.read(tb, kSpectrumBins);
        int tp2 = 0; for (int i = 1; i < tn; ++i) if (tb[i] > tb[tp2]) tp2 = i;
        const float lo2 = sa.freqLow(), hi2 = sa.freqHigh();
        const float fTap = lo2 * std::pow(hi2 / lo2, (float)tp2 / (tn - 1));
        std::printf("tap spectrum: peak %.0f Hz\n", fTap);
        CHECK(fTap > 300.0f && fTap < 550.0f, "tap analyzer sees its own 400 Hz source");
    }

    if (failures == 0) std::printf("Spectrum: all tests passed\n");
    else std::printf("Spectrum: %d failures\n", failures);
    return failures ? 1 : 0;
}
