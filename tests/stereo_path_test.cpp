// MIX.G — стерео-корректность всех нативных ядер.
//
// Что доказываем (в стерео-шине):
//   1) ядро не схлопывает стерео в моно (L_out != R_out при L_in != R_in);
//   2) обрабатывающие ядра реально меняют ОБА канала, а не только L;
//   3) канально-независимые ядра не перекрёстно смешивают L/R.
//
// Ядра делятся на профили, т.к. у них разные дефолты и разная природа:
//   * INDEP  — канально-независимы (EQ, задержка, компрессор с общим gain,
//              гейт, лимитер, де-эссер). Полная кросс-проверка.
//   * MIXING — по определению смешивают L/R (реверб, хорус, драм-эхо).
//              Проверяем только «не моно и не пусто».
//   * GEN    — генератор: пишет в ОБА канала (входа нет).
//
// Параметры некоторых ядер при дефолте прозрачны (gate открыт, delay time=0,
// limiter не срабатывает на 0.4). Для них тест настраивает ядро через set()
// по ИМЕНАМ параметров, чтобы работа ядра вообще была видна.
#include "dsp/Kernel.h"
#include "plan/KernelRegistry.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace mixg;

static int failures = 0;
static int checked  = 0;
#define CHECK(cond, ctx, msg) do { \
    if (!(cond)) { std::printf("FAIL [%s]: %s\n", ctx, msg); ++failures; } } while (0)

static constexpr int kSr    = 48000;
static constexpr int kBlock = 64;

enum Profile { INDEP, MIXING, GEN };

static Profile profileOf(const char* type) {
    static const char* mixing[] = { "reverb", "delayfx", "calfchorus", "calfphaser",
                                    "dfhall", "dfroom", "dfplate", "dfearly" };
    for (const char* m : mixing) if (std::strcmp(type, m) == 0) return MIXING;
    if (std::strcmp(type, "gen") == 0) return GEN;
    return INDEP;
}

// Конфигуратор: выставить «срабатывающие» значения по именам параметров.
// Возвращает true, если хоть что-то поменяли.
static bool configure(const KernelDesc* d, std::vector<float>& v) {
    v.assign(d->n_params, 0.f);
    for (int k = 0; k < d->n_params; ++k) v[k] = d->params[k].def;
    auto setByName = [&](const char* nm, float val) -> bool {
        for (int k = 0; k < d->n_params; ++k)
            if (std::strcmp(d->params[k].name, nm) == 0) { v[k] = val; return true; }
        return false;
    };
    const char* t = d->type;
    if (std::strcmp(t, "gate") == 0) {
        // Детектор гейта — моно-сумма 0.5*(L+R). При R=0.25·L моно-пик ≈
        // −12 дБ. Порог −6 дБ ВЫШЕ уровня → гейт закрывается (range 60 дБ),
        // оба канала затухают синхронно (gain общий) — L≠R сохраняется.
        setByName("threshold", -6.f);
        return true;
    }
    if (std::strcmp(t, "delay") == 0) {
        // time=100мс: выход сдвинут во времени → отличается от входа.
        setByName("time", 100.f);
        return true;
    }
    if (std::strcmp(t, "lsplimiter") == 0) {
        // Потолок -20 дБ: наш сигнал 0.4 (-8 дБ) заведомо выше → сработает.
        setByName("threshold", -20.f);
        return true;
    }
    if (std::strcmp(t, "lspgate") == 0) {
        // LSP Gate: имя порога может отличаться — пробуем распространённые.
        setByName("gt_thresh", -6.f);
        setByName("threshold", -6.f);
        setByName("thresh", -6.f);
        return true;
    }
    // Остальные по умолчанию непрозрачны (eq8 gain, comp сработает на 0.4,
    // deesser, mbcomp) — оставляем дефолт.
    return false;
}

struct RunResult { std::vector<float> L, R; };

static RunResult runKernel(const KernelDesc* d, const std::vector<float>& inL,
                           const std::vector<float>& inR, bool config) {
    void* st = makeKernelState(d, kSr);
    if (config) {
        std::vector<float> v;
        configure(d, v);
        d->set(st, v.data(), false);
    }
    RunResult res;
    res.L.assign(inL.size(), 0.f);
    res.R.assign(inR.size(), 0.f);
    std::vector<float> L(kBlock), R(kBlock);
    for (size_t off = 0; off + kBlock <= inL.size(); off += kBlock) {
        for (int i = 0; i < kBlock; ++i) {
            L[i] = inL[off + i];
            R[i] = (inL.data() == inR.data()) ? inL[off + i] : inR[off + i];
        }
        ScParams sc{};
        if (d->process) d->process(st, L.data(), R.data(), kBlock, sc);
        for (int i = 0; i < kBlock; ++i) { res.L[off + i] = L[i]; res.R[off + i] = R[i]; }
    }
    freeKernelState(d, st);
    return res;
}

static float rms(const std::vector<float>& b, size_t from) {
    double s = 0; size_t n = 0;
    for (size_t i = from; i < b.size(); ++i) { s += double(b[i]) * b[i]; ++n; }
    return n ? float(std::sqrt(s / double(n))) : 0.f;
}
static float maxDiff(const std::vector<float>& a, const std::vector<float>& b, size_t from) {
    float m = 0.f;
    for (size_t i = from; i < a.size(); ++i) m = std::max(m, std::fabs(a[i] - b[i]));
    return m;
}
static bool identity(const std::vector<float>& in, const std::vector<float>& out, size_t from) {
    return maxDiff(in, out, from) < 1e-7f;
}

static std::vector<float> noiseAmp(int n, float amp, uint32_t seed) {
    std::vector<float> v(n);
    uint32_t s = seed;
    for (int i = 0; i < n; ++i) {
        s = s * 1664525u + 1013904223u;
        v[i] = (float(int32_t(s)) / 2147483648.0f) * amp;
    }
    return v;
}

int main() {
    const std::vector<NativeInfo>& cat = nativeKernelCatalog();
    const int n = kSr;
    const size_t settle = 8192;

    std::printf("== Стерео-путь нативных ядер (%zu) ==\n", cat.size());

    for (const NativeInfo& entry : cat) {
        const KernelDesc* d = findNativeKernel(entry.type);
        if (!d || !d->process) { std::printf("skip %-10s (нет desc)\n", entry.type); continue; }
        ++checked;
        const Profile prof = profileOf(entry.type);

        auto base = noiseAmp(n, 0.4f, 0xABCDEF01u);
        std::vector<float> inL(n), inR(n);
        for (int i = 0; i < n; ++i) { inL[i] = base[i]; inR[i] = base[i] * 0.25f; }

        RunResult a = runKernel(d, inL, inR, /*config=*/true);

        // (1) Нет mid-sum: L_out и R_out различимы (входы были разные).
        const float diffLR = maxDiff(a.L, a.R, settle);
        CHECK(diffLR > 1e-4f, entry.type, "L_out == R_out → стерео схлопнуто в моно");

        // (2) Обработка в обоих каналах (только для INDEP/MIXING, не GEN).
        if (prof != GEN) {
            const bool rChanged = !identity(inR, a.R, settle);
            const bool lChanged = !identity(inL, a.L, settle);
            CHECK(lChanged, entry.type, "L-канал не обработан (выход == вход)");
            CHECK(rChanged, entry.type, "R-канал не обработан (выход == вход)");
        }

        // (3) Кросс-проверка: канально-независимое ядро при перестановке
        //     входов даёт переставленные выходы. Только для INDEP.
        float cross = 0.f;
        if (prof == INDEP) {
            RunResult b = runKernel(d, inR, inL, /*config=*/true);
            cross = maxDiff(a.L, b.R, settle);
            const float scale = std::max(rms(a.L, settle), 1e-3f);
            CHECK(cross < 0.02f * scale, entry.type,
                  "каналы перекрёстно перепутаны (L зависит от R-входа)");
        }

        const char* pname = prof == GEN ? "GEN" : (prof == MIXING ? "MIX" : "IND");
        std::printf("  %-10s [%s] dLR=%.2e rmsL=%.3f rmsR=%.3f %s%.2e\n",
                    entry.type, pname, diffLR, rms(a.L, settle), rms(a.R, settle),
                    prof == INDEP ? "cross=" : "cross=n/a ", cross);
    }

    // Генератор: пишет в ОБА канала.
    {
        const KernelDesc* d = findNativeKernel("gen");
        if (d && d->process) {
            void* st = makeKernelState(d, kSr);
            std::vector<float> v(d->n_params, 0.f);
            for (int k = 0; k < d->n_params; ++k) v[k] = d->params[k].def;
            if (d->n_params > 3) { v[2] = 1.0f; v[3] = 0.5f; }  // pink on/level
            d->set(st, v.data(), false);
            std::vector<float> L(kBlock, 0.f), R(kBlock, 0.f);
            ScParams sc{};
            for (int b = 0; b < 50; ++b) d->process(st, L.data(), R.data(), kBlock, sc);
            const float eL = rms(L, 0), eR = rms(R, 0);
            std::printf("  gen: rmsL=%.4f rmsR=%.4f\n", eL, eR);
            CHECK(eL > 1e-3f && eR > 1e-3f, "gen", "генератор должен писать в оба канала");
            freeKernelState(d, st);
        }
    }

    if (failures == 0) std::printf("Stereo-path: all %d kernels passed\n", checked);
    else std::printf("Stereo-path: %d failures\n", failures);
    return failures ? 1 : 0;
}
