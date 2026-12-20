// MIX.G — ширина стереобазы (M/S) у стерео-канала.
//
// width: 0% — моно (L=R=(L+R)/2), 100% — штатно, 200% — расширено (M ± 2S).
// Регулировка действует на стерео-путь (после фейдера, до панорамы/посылов),
// у моно-канала не применяется.
#include "plan/PlanCompiler.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace mixg;

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("FAIL: %s\n", msg); ++failures; } } while (0)

namespace {

constexpr int kBlock = 64;

void baseModel(EngineModel& m, int strips) {
    m.sampleRate = 48000;
    m.period     = kBlock;
    m.stripCount.store(strips);
    m.busCount.store(0);
    m.auxCount.store(0);
    m.fxCount.store(0);
    m.outCount.store(2);
    for (int i = 0; i < strips; ++i) {
        auto& s = m.strips[static_cast<size_t>(i)];
        s.active.store(1);
        s.physInput.store(0);
        s.physInputR.store(1);
        s.stereo.store(1);
        s.slotCount.store(0);
        s.faderDb.value.store(0.0f);
        s.pan.value.store(0.0f);
    }
    for (int o = 0; o < 2; ++o) {
        m.outs[static_cast<size_t>(o)].physOutput.store(o);
        m.outs[static_cast<size_t>(o)].active.store(1);
    }
    m.outs[0].enabled[outSrcMasterL(0)].store(1);
    m.outs[1].enabled[outSrcMasterR(0)].store(1);
    m.bumpRevision();
}

// Подать L=0.5, R=-0.5 (см. ниже) и вернуть postL/postR последнего сэмпла.
struct LR { float l = 0, r = 0; };
LR runConst(Plan& p, float inL, float inR, int blocks = 16) {
    std::vector<float> a(kBlock, inL), b(kBlock, inR);
    std::vector<float> o0(kBlock, 0.0f), o1(kBlock, 0.0f);
    const float* ip[2] = { a.data(), b.data() };
    float* op[2] = { o0.data(), o1.data() };
    for (int i = 0; i < blocks; ++i) p.run(ip, 2, op, 2, kBlock);
    return { p.strips[0].postL[kBlock - 1], p.strips[0].postR[kBlock - 1] };
}

} // namespace

int main() {
    PlanCompiler compiler;
    std::string err;

    // 1) width=0 → моно: L=R=(L+R)/2. Вход L=0.5, R=-0.5 → оба 0.
    {
        EngineModel m;
        baseModel(m, 1);
        m.strips[0].width.value.store(0.0f);
        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p != nullptr, "compile width=0");
        if (p) {
            const LR y = runConst(*p, 0.5f, -0.5f);
            CHECK(std::fabs(y.l) < 1e-4f && std::fabs(y.r) < 1e-4f,
                  "width 0 collapses opposite L/R to mono (mid only)");
            const LR y2 = runConst(*p, 0.4f, 0.2f);
            CHECK(std::fabs(y2.l - 0.3f) < 1e-4f && std::fabs(y2.r - 0.3f) < 1e-4f,
                  "width 0: L=R=(L+R)/2");
        }
    }

    // 2) width=100 → штатная ширина (L/R без изменений).
    {
        EngineModel m;
        baseModel(m, 1);
        m.strips[0].width.value.store(100.0f);
        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p != nullptr, "compile width=100");
        if (p) {
            const LR y = runConst(*p, 0.5f, -0.25f);
            CHECK(std::fabs(y.l - 0.5f) < 1e-4f && std::fabs(y.r + 0.25f) < 1e-4f,
                  "width 100 is transparent");
        }
    }

    // 3) width=200 → расширение: M=(L+R)/2, S=(L−R)/2, L'=M+2S, R'=M−2S.
    {
        EngineModel m;
        baseModel(m, 1);
        m.strips[0].width.value.store(200.0f);
        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p != nullptr, "compile width=200");
        if (p) {
            const LR y = runConst(*p, 0.5f, -0.25f);
            const float M = 0.5f * (0.5f - 0.25f), S = 0.5f * (0.5f + 0.25f);
            CHECK(std::fabs(y.l - (M + 2.0f * S)) < 1e-4f &&
                  std::fabs(y.r - (M - 2.0f * S)) < 1e-4f,
                  "width 200 widens midside");
        }
    }

    // 4) Моно-канал (stereo=0): width не применяется.
    {
        EngineModel m;
        baseModel(m, 1);
        m.strips[0].stereo.store(0);
        m.strips[0].width.value.store(0.0f);
        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p != nullptr, "compile mono strip width=0");
        if (p) {
            // Моно-канал: один вход, width не влияет на postMono.
            std::vector<float> a(kBlock, 0.5f), o0(kBlock, 0.0f), o1(kBlock, 0.0f);
            const float* ip[2] = { a.data(), a.data() };
            float* op[2] = { o0.data(), o1.data() };
            for (int i = 0; i < 16; ++i) p->run(ip, 1, op, 1, kBlock);
            CHECK(std::fabs(p->strips[0].postMono[kBlock - 1] - 0.5f) < 1e-4f,
                  "mono strip unaffected by width");
        }
    }

    if (failures == 0) std::printf("Width: all tests passed\n");
    else std::printf("Width: %d failures\n", failures);
    return failures ? 1 : 0;
}
