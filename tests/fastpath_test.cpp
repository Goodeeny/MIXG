// MIX.G — тест fast-path параметров:
//   * фейдер меняет выход БЕЗ пересборки плана (revision неизменна);
//   * mute плавно уводит в тишину, а не щёлкает;
//   * параметры модели применяются при пересборке.
#include "control/FastPath.h"
#include "plan/Plan.h"
#include "plan/PlanCompiler.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace mixg;

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("FAIL: %s\n", msg); ++failures; } } while (0)

namespace {

void fillModel(EngineModel& m, int outs = 1) {
    m.sampleRate = 48000;
    m.period     = 64;
    m.stripCount.store(1);
    m.outCount.store(outs);
    m.strips[0].active.store(1);
    m.strips[0].physInput.store(0);
    m.strips[0].pan.value.store(0.0f);
    m.strips[0].faderDb.value.store(0.0f);
    m.outs[0].physOutput.store(0);
    m.outs[0].enabled[0].store(1);
    if (outs > 1) {
        m.outs[1].physOutput.store(1);
        m.outs[1].enabled[1].store(1);
    }
    m.bumpRevision();
}

float runBlock(Plan& p, float sample, int blocks = 4) {
    static constexpr int kBlock = 64;
    std::vector<float> in(kBlock, sample);
    std::vector<float> out(kBlock, 0.0f);
    const float* ip[1] = { in.data() };
    float*       op[1] = { out.data() };
    for (int b = 0; b < blocks; ++b) p.run(ip, 1, op, 1, kBlock);
    return out[kBlock - 1];
}

} // namespace

int main() {
    EngineModel m;
    fillModel(m);

    PlanCompiler compiler;
    std::string err;
    auto plan = compiler.compile(m, nullptr, &err);
    CHECK(plan != nullptr, "compile");
    if (!plan) return 1;

    const uint64_t rev0 = plan->revision;

    // −3 dB: центр панорамы по Ardour pan-law (Panner1in2out):
    //   scale = 2 − 4·10^(−3/20) = −0.831783138; coeff(x)=x·(scale·x+1−scale)
    //   центр x=0.5 → 0.70795 (≈ −3 dB). Раньше был cos45°=0.70711.
    constexpr float kScale  = -0.831783138f;
    constexpr float kCenter = 0.5f * (kScale * 0.5f + 1.0f - kScale);

    // 1) Базовая громкость.
    float y = runBlock(*plan, 0.5f);
    CHECK(std::fabs(y - 0.5f * kCenter) < 1e-4f, "unity fader must pass through");

    // 2) Fader через fast-path: -6 dB ≈ 0.501 * 0.5.
    CHECK(storeStripParam(plan.get(), 0, "faderDb", -6.0f), "store fader");
    CHECK(plan->revision == rev0, "parameter change must not bump revision");
    y = runBlock(*plan, 0.5f, 8);
    CHECK(std::fabs(y - 0.5f * 0.501187f * kCenter) < 1e-3f,
          "fader must attenuate without recompile");

    // 3) Pan вправо: правый канал громче.
    storeStripParam(plan.get(), 0, "faderDb", 0.0f);
    storeStripParam(plan.get(), 0, "pan", 1.0f);
    constexpr int n = 64;
    std::vector<float> in(n, 0.5f), outL(n, 0.0f), outR(n, 0.0f);
    const float* ip[1] = { in.data() };
    float* op[2] = { outL.data(), outR.data() };
    EngineModel m2;
    fillModel(m2, 2);
    auto p2 = compiler.compile(m2, nullptr, &err);
    CHECK(p2 != nullptr, "compile stereo");
    if (p2) {
        storeStripParam(p2.get(), 0, "pan", 1.0f);
        for (int b = 0; b < 8; ++b) p2->run(ip, 1, op, 2, n);
        CHECK(outR[n - 1] > outL[n - 1], "pan right must favour R");
        CHECK(std::fabs(outR[n - 1] - 0.5f) < 1e-3f, "pan hard right: R at unity");
        CHECK(std::fabs(outL[n - 1]) < 1e-4f, "pan hard right: L silent");
    }

    // 4) Mute: плавно, за несколько блоков уходит в ноль.
    storeStripParam(plan.get(), 0, "pan", 0.0f);
    storeStripParam(plan.get(), 0, "faderDb", 0.0f);
    runBlock(*plan, 0.5f, 8);
    storeStripParam(plan.get(), 0, "mute", 1.0f);
    y = runBlock(*plan, 0.5f, 1);
    CHECK(y < 0.5f * kCenter, "mute must ramp down, not step");
    y = runBlock(*plan, 0.5f, 4);
    CHECK(std::fabs(y) < 1e-4f, "mute must reach silence");

    // 5) Модель → план при пересборке: параметры из модели стартуют в плане.
    m.strips[0].faderDb.value.store(-12.0f);
    m.bumpRevision();
    auto p3 = compiler.compile(m, nullptr, &err);
    CHECK(p3 != nullptr, "recompile");
    if (p3) {
        CHECK(std::fabs(p3->strips[0].faderDb.load() + 12.0f) < 1e-4f,
              "model fader must seed plan");
    }

    // 6) Неизвестный параметр отвергается.
    CHECK(!storeStripParam(plan.get(), 0, "bogus", 1.0f), "unknown param rejected");
    CHECK(!storeStripParam(plan.get(), 99, "faderDb", 1.0f), "out-of-range strip rejected");

    if (failures == 0) std::printf("FastPath: all tests passed\n");
    else std::printf("FastPath: %d failures\n", failures);
    return failures ? 1 : 0;
}
