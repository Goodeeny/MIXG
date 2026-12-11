// MIX.G — что быстрее в стерео-шине: один вызов process(L,R) или
// два продода processMono по каналу?
//
// Для ядер БЕЗ нативного стерео-пути (если process просто вызывает processMono
// для L, затем для R) — два моно-вызова дешевле или равны. Для ядер с честным
// стерео-путём (EQ8 с раздельными z, стерео-линкованный детектор) один вызов
// обычно дешевле: нет повторного расчёта коэффициентов/огибающей.
//
// Метод: один и тот же сигнал, много блоков, замер wall-clock. RT-точность не
// нужна — интересует отношение «два моно / одно стерео».
#include "dsp/Kernel.h"
#include "plan/KernelRegistry.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

using namespace mixg;

static constexpr int kSr    = 48000;
static constexpr int kBlock = 64;
static constexpr int kIters = 200000;   // блоков на замер (~4.3 мин аудио)

using Clock = std::chrono::steady_clock;

static std::vector<float> noise(uint32_t seed) {
    std::vector<float> v(kBlock);
    uint32_t s = seed;
    for (int i = 0; i < kBlock; ++i) {
        s = s * 1664525u + 1013904223u;
        v[i] = (float(int32_t(s)) / 2147483648.0f) * 0.3f;
    }
    return v;
}

// Стерео-вызов: process(L,R) kIters раз.
static double timeStereo(const KernelDesc* d, void* st,
                         const std::vector<float>& srcL, const std::vector<float>& srcR) {
    std::vector<float> L(kBlock), R(kBlock);
    ScParams sc{};
    // прогревочный блок
    for (int i = 0; i < kBlock; ++i) { L[i] = srcL[i]; R[i] = srcR[i]; }
    d->process(st, L.data(), R.data(), kBlock, sc);
    auto t0 = Clock::now();
    for (int it = 0; it < kIters; ++it) {
        for (int i = 0; i < kBlock; ++i) { L[i] = srcL[i]; R[i] = srcR[i]; }
        d->process(st, L.data(), R.data(), kBlock, sc);
    }
    auto t1 = Clock::now();
    double acc = L[0] + R[0];          // не дать оптимизатору выкинуть цикл
    if (acc == 12345.f) std::printf(".");
    return std::chrono::duration<double, std::micro>(t1 - t0).count();
}

// Два моно-вызова: processMono(buf) для L, затем для R.
static double timeTwoMono(const KernelDesc* d, void* st,
                          const std::vector<float>& srcL, const std::vector<float>& srcR) {
    std::vector<float> L(kBlock), R(kBlock);
    ScParams sc{};
    auto procMono = [&](float* buf) {
        if (d->processMono) d->processMono(st, buf, kBlock, sc);
        else                d->process(st, buf, buf, kBlock, sc);
    };
    for (int i = 0; i < kBlock; ++i) { L[i] = srcL[i]; R[i] = srcR[i]; }
    procMono(L.data()); procMono(R.data());
    auto t0 = Clock::now();
    for (int it = 0; it < kIters; ++it) {
        for (int i = 0; i < kBlock; ++i) { L[i] = srcL[i]; R[i] = srcR[i]; }
        procMono(L.data());
        procMono(R.data());
    }
    auto t1 = Clock::now();
    double acc = L[0] + R[0];
    if (acc == 12345.f) std::printf(".");
    return std::chrono::duration<double, std::micro>(t1 - t0).count();
}

int main() {
    const std::vector<NativeInfo>& cat = nativeKernelCatalog();
    const auto srcL = noise(0x11111111u);
    const auto srcR = noise(0x22222222u);

    std::printf("%-12s %12s %12s %10s\n", "kernel", "stereo(us)", "2xmono(us)", "2mono/st");
    std::printf("%s\n", std::string(50, '-').c_str());

    for (const NativeInfo& e : cat) {
        const KernelDesc* d = findNativeKernel(e.type);
        if (!d || !d->process) continue;

        void* st = makeKernelState(d, kSr);
        const double ts = timeStereo(d, st, srcL, srcR);
        freeKernelState(d, st);

        st = makeKernelState(d, kSr);
        const double tm = timeTwoMono(d, st, srcL, srcR);
        freeKernelState(d, st);

        std::printf("%-12s %12.1f %12.1f %9.2fx\n", e.type, ts, tm, tm / ts);
    }
    return 0;
}
