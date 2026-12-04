// Полный путь Plan::run с EQ8 на всех стрипах — тот же код, что зовёт
// RT-цикл движка. Цель: ловить искажения, которые рождаются не в ядре,
// а в summing/мастере/выходной матрице.
//
//   eq8_plan [channels] [slots_per_strip] [gain_db] [amp] [blocks]
//
// Каналу i — синус 60·2^(i%8) Гц. Все стрипы → MAIN (outs[0|1] = L|R).
// Метрики: пик, RMS, доля сэмплов вне [-1, 1] (там работает master-клип),
// NaN/Inf.
#include "plan/KernelRegistry.h"
#include "plan/Model.h"
#include "plan/Plan.h"
#include "plan/PlanCompiler.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>

using namespace mixg;

int main(int argc, char** argv) {
    const int   chans  = argc > 1 ? std::atoi(argv[1]) : 8;
    const int   slots  = argc > 2 ? std::atoi(argv[2]) : 1;
    const float gain   = argc > 3 ? (float)std::atof(argv[3]) : 12.0f;
    const float amp    = argc > 4 ? (float)std::atof(argv[4]) : 0.1f;
    const int   blocks = argc > 5 ? std::atoi(argv[5]) : 400;

    EngineModel m;
    m.sampleRate = 48000;
    m.period     = 64;
    m.stripCount.store(chans);
    m.outCount.store(2);

    for (int i = 0; i < chans; ++i) {
        auto& s = m.strips[static_cast<size_t>(i)];
        s.active.store(1);
        s.physInput.store(i);
        s.faderDb.value.store(0.0f);
        s.slotCount.store(static_cast<uint8_t>(slots));
        for (int k = 0; k < slots; ++k) {
            SlotModel& sl = s.slots[static_cast<size_t>(k)];
            sl.type = "eq8";
            const KernelDesc* kd = findNativeKernel("eq8");
            int nv = 0;
            for (; kd && nv < kd->n_params; ++nv) {
                sl.values[nv].value.store(kd->params[nv].def);
            }
            sl.valueCount.store(static_cast<uint8_t>(nv));
            // Полоса 3 (1 кГц): усиление = gain, все остальные полосы — 0.
            const int b = 3 * 6;
            sl.values[b + 3].value.store(gain);   // GAIN
        }
    }
    m.outs[0].physOutput.store(0); m.outs[0].enabled[0].store(1);
    m.outs[1].physOutput.store(1); m.outs[1].enabled[1].store(1);
    m.bumpRevision();

    PlanCompiler compiler;
    std::string err;
    std::unique_ptr<Plan> p(compiler.compile(m, nullptr, &err));
    if (!p) { std::printf("compile failed: %s\n", err.c_str()); return 1; }

    const int N = 64;
    std::vector<std::vector<float>> in(chans, std::vector<float>(N));
    std::vector<const float*> ip(chans);
    std::vector<float> outL(N), outR(N);
    float* op[2] = { outL.data(), outR.data() };
    std::vector<double> phase(chans, 0.0);

    float peak = 0; double sumsq = 0; long total = 0, oob = 0, bad = 0;
    for (int blk = 0; blk < blocks; ++blk) {
        for (int c = 0; c < chans; ++c) {
            const double w = 2 * M_PI * 60.0 * std::pow(2.0, c % 8) / 48000.0;
            for (int i = 0; i < N; ++i) {
                in[c][i] = (float)(amp * std::sin(phase[c]));
                phase[c] += w;
            }
            ip[c] = in[c].data();
        }
        p->run(ip.data(), chans, op, 2, N);
        // Считаем только после прогрева (первые 50 блоков — фильтры).
        if (blk < 50) continue;
        for (int c2 = 0; c2 < 2; ++c2) {
            const float* y = c2 ? outR.data() : outL.data();
            for (int i = 0; i < N; ++i) {
                total++;
                if (!std::isfinite(y[i])) ++bad;
                if (y[i] > 1.0f || y[i] < -1.0f) ++oob;
                if (std::fabs(y[i]) > peak) peak = std::fabs(y[i]);
                sumsq += (double)y[i] * y[i];
            }
        }
    }
    std::printf("каналов %d, EQ-слотов/стрип %d, gain %+.1f дБ, вход %.3f\n",
                chans, slots, gain, amp);
    std::printf("выход: пик %.4f, rms %.4f, вне [-1,1]: %ld (%.2f%%), NaN/Inf: %ld\n",
                peak, std::sqrt(sumsq / (double)total), oob,
                100.0 * (double)oob / (double)total, bad);
    return 0;
}
