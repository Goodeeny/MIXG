// MIX.G — тест AUX-шин и FX-каналов: посылы, возврат, матрица выхода.
//
// AUX не должен попадать в мастер по умолчанию (это монитор), а FX-канал
// обязан возвращать wet в мастер через свой фейдер.
#include "plan/PlanCompiler.h"
#include "plan/PlanMatrix.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace mixg;

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); ++failures; } } while (0)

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
        s.physInput.store(i);
        s.pan.value.store(0.0f);      // центр = -3 дБ на канал
        s.faderDb.value.store(0.0f);
        s.slotCount.store(0);
    }
    for (int o = 0; o < 2; ++o) {
        m.outs[static_cast<size_t>(o)].physOutput.store(o);
        m.outs[static_cast<size_t>(o)].active.store(1);
    }
    m.outs[0].enabled[outSrcMasterL(0)].store(1);
    m.outs[1].enabled[outSrcMasterR(0)].store(1);
    m.bumpRevision();
}

struct Out {
    float mL = 0, mR = 0, o0 = 0, o1 = 0;
};

// Подать константу на все входы и вернуть хвост последнего блока.
// Буферы выходов чистятся перед каждым блоком — как у ALSA, который каждый
// цикл отдаёт один и тот же буфер, не содержащий нашей суммы.
Out runConst(Plan& p, float v, int blocks = 12) {
    std::vector<float> in(kBlock, v);
    std::vector<float> out0(kBlock, 0.0f), out1(kBlock, 0.0f);
    const float* ip[1] = { in.data() };
    float*       op[2] = { out0.data(), out1.data() };

    Out last{};
    for (int b = 0; b < blocks; ++b) {
        std::fill(out0.begin(), out0.end(), 0.0f);
        std::fill(out1.begin(), out1.end(), 0.0f);
        p.run(ip, 1, op, 2, kBlock);
        last = Out{ p.masterL[kBlock - 1], p.masterR[kBlock - 1],
                    out0[kBlock - 1], out1[kBlock - 1] };
    }
    return last;
}

const float kPanCenter = 0.70710678f;   // -3 дБ

} // namespace

int main() {
    PlanCompiler compiler;
    std::string err;

    // 1) AUX по умолчанию не слышен в мастере, но приходит на свой физический выход.
    {
        EngineModel m;
        baseModel(m, 1);
        m.auxCount.store(1);
        m.auxes[0].active.store(1);
        m.strips[0].mainSend.store(0);
        m.strips[0].sends[kAuxBase].value.store(0.0f);       // пре-посыл 0 дБ
        m.strips[0].sendPre[kAuxBase].store(1);
        m.outs[0].enabled[outSrcMasterL(0)].store(0);        // выход 0 = только AUX
        m.outs[0].enabled[outSrcAux(0)].store(1);

        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p != nullptr, "compile with aux");
        if (p) {
            const Out y = runConst(*p, 0.5f);
            CHECK(std::fabs(y.mL) < 1e-4f, "aux not in master by default");
            // МОНО-AUX: панорама не применяется, на физ-выход идёт как есть.
            CHECK(std::fabs(y.o0 - 0.5f) < 5e-3f, "aux reaches physical output");
        }
    }

    // 2) Фейдер AUX управляет уровнем на выходе.
    {
        EngineModel m;
        baseModel(m, 1);
        m.auxCount.store(1);
        m.auxes[0].active.store(1);
        m.auxes[0].faderDb.value.store(-6.0f);
        m.strips[0].mainSend.store(0);
        m.strips[0].sends[kAuxBase].value.store(0.0f);
        m.strips[0].sendPre[kAuxBase].store(1);
        m.outs[0].enabled[outSrcMasterL(0)].store(0);
        m.outs[0].enabled[outSrcAux(0)].store(1);

        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p != nullptr, "compile aux fader");
        if (p) {
            const Out y = runConst(*p, 0.5f);
            CHECK(std::fabs(y.o0 - 0.5f * 0.501187f) < 5e-3f, "aux fader -6 dB applies");
        }
    }

    // 3) FX-канал возвращает wet в мастер через свой фейдер.
    {
        EngineModel m;
        baseModel(m, 1);
        m.fxCount.store(1);
        m.fx[0].active.store(1);
        m.strips[0].mainSend.store(0);
        m.strips[0].sends[kFxBase].value.store(0.0f);        // пост-посыл
        m.strips[0].sendPre[kFxBase].store(0);

        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p != nullptr, "compile fx return");
        if (p) {
            const Out y = runConst(*p, 0.5f);
            const float expected = 0.5f * kPanCenter;
            CHECK(std::fabs(y.mL - expected) < 5e-3f, "fx wet returns to master");
            CHECK(std::fabs(y.mR - expected) < 5e-3f, "fx wet returns to master R");
        }
    }

    // 4) FX mute снимает wet с мастера.
    {
        EngineModel m;
        baseModel(m, 1);
        m.fxCount.store(1);
        m.fx[0].active.store(1);
        m.fx[0].mute.store(1);
        m.strips[0].mainSend.store(0);
        m.strips[0].sends[kFxBase].value.store(0.0f);

        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p != nullptr, "compile muted fx");
        if (p) {
            const Out y = runConst(*p, 0.5f);
            CHECK(std::fabs(y.mL) < 1e-4f, "muted fx is silent in master");
        }
    }

    // 5) Сабгруппа + AUX + FX одновременно: каждый узел на своём месте.
    {
        EngineModel m;
        baseModel(m, 1);
        m.busCount.store(1);
        m.buses[0].active.store(1);
        m.auxCount.store(1);
        m.auxes[0].active.store(1);
        m.fxCount.store(1);
        m.fx[0].active.store(1);

        auto& s = m.strips[0];
        s.sends[kAuxBase].value.store(0.0f);
        s.sendPre[kAuxBase].store(0);

        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p != nullptr, "compile all destination types");
        if (p) {
            CHECK(p->auxes.size() == 1, "aux node built");
            CHECK(p->fx.size() == 1, "fx node built");
            CHECK(p->destL[kAuxBase] == p->auxes[0].auxL, "aux destination wired");
            CHECK(p->destL[kFxBase] == p->fx[0].fxL, "fx destination wired");
            const Out y = runConst(*p, 0.5f);
            CHECK(std::fabs(y.mL - 0.5f * kPanCenter) < 5e-3f,
                  "dry channel in subgroup reaches master");
        }
    }

    // 6) AUX НИКОГДА не возвращается в мастер — только на физвыход.
    {
        EngineModel m;
        baseModel(m, 1);
        m.auxCount.store(1);
        m.auxes[0].active.store(1);
        m.strips[0].mainSend.store(0);
        m.strips[0].sends[kAuxBase].value.store(0.0f);
        m.strips[0].sendPre[kAuxBase].store(1);
        m.outs[0].enabled[outSrcMasterL(0)].store(0);

        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p != nullptr, "compile aux no-master");
        if (p) {
            const Out y = runConst(*p, 0.5f);
            CHECK(std::fabs(y.mL) < 1e-4f, "aux never returns to master");
        }
    }

    // 6b) AUX в режиме матрицы (postMaster): питается сигналом мастера
    //     (post-master) и обрабатывается после него; на физвыход — как AUX.
    {
        EngineModel m;
        baseModel(m, 1);
        m.auxCount.store(1);
        m.auxes[0].active.store(1);
        m.auxes[0].postMaster.store(1);
        m.master.gainDb.value.store(-6.0f);       // мастер −6 дБ
        m.outs[0].enabled[outSrcMasterL(0)].store(0);
        m.outs[0].enabled[outSrcAux(0)].store(1);  // выход 0 — только AUX

        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p != nullptr, "compile aux post-master");
        if (p) {
            const Out y = runConst(*p, 0.5f);
            // Моно-выход, моно-AUX: сигнал мастера (уже с gain −6 дБ) →
            // AUX (фейдер 0 дБ) → в моно-выход без доп. веса.
            const float expect = 0.5f * kPanCenter * 0.501187f;
            CHECK(std::fabs(y.o0 - expect) < 5e-3f,
                  "post-master AUX gets master signal (after master gain)");
            CHECK(std::fabs(y.mL - 0.5f * kPanCenter * 0.501187f) < 5e-3f,
                  "master itself unaffected by post-master AUX");
        }
    }

    // 6c) Точка съёма мастера для режима матрицы (matrixSrc):
    //     pre-fader (1) — до gain мастера; pre slot 1 (2) — до цепочки.
    {
        // Мастер: gain −6 дБ, слот 0 = delay (time 100 мс → для константы
        // на выходе цепочки 0). Значит pre-slot-1 должен дать сигнал входа,
        // pre-fader — тишину (после delay), post — тишину с gain.
        EngineModel m;
        baseModel(m, 1);
        m.auxCount.store(1);
        m.auxes[0].active.store(1);
        m.auxes[0].postMaster.store(1);
        m.master.gainDb.value.store(-6.0f);
        m.master.slotCount.store(1);
        m.master.slots[0].type = "delay";
        m.master.slots[0].valueCount.store(1);
        m.master.slots[0].values[0].value.store(100.0f);
        m.outs[0].enabled[outSrcMasterL(0)].store(0);
        m.outs[0].enabled[outSrcAux(0)].store(1);

        const float mAux = 0.5f * kPanCenter;

        // post (0): после delay-цепочки и gain −6 дБ → на AUX ≈ 0
        m.auxes[0].matrixSrc.store(0);
        {
            auto p = compiler.compile(m, nullptr, &err);
            CHECK(p != nullptr, "compile matrix post");
            if (p) {
                const Out y = runConst(*p, 0.5f);
                CHECK(std::fabs(y.o0) < 1e-3f, "matrix post: delay makes master silent");
            }
        }
        // pre-fader (1): после delay-цепочки, до gain → тоже ≈ 0 (сигнал
        // задержан), но не зависит от gain.
        m.auxes[0].matrixSrc.store(1);
        {
            auto p = compiler.compile(m, nullptr, &err);
            CHECK(p != nullptr, "compile matrix pre-fader");
            if (p) {
                const Out y = runConst(*p, 0.5f);
                CHECK(std::fabs(y.o0) < 1e-3f, "matrix pre-fader: delay in chain → silent");
            }
        }
        // pre slot 1 (2): до delay-цепочки → вход мастера (0.5·pan), без gain.
        m.auxes[0].matrixSrc.store(2);
        {
            auto p = compiler.compile(m, nullptr, &err);
            CHECK(p != nullptr, "compile matrix pre-slot1");
            if (p) {
                const Out y = runConst(*p, 0.5f);
                CHECK(std::fabs(y.o0 - mAux) < 5e-3f,
                      "matrix pre-slot1: taps master input before chain and gain");
            }
        }
        // pre-fader без цепочки: сигнал входа (без gain −6 дБ).
        m.master.slotCount.store(0);
        m.auxes[0].matrixSrc.store(1);
        {
            auto p = compiler.compile(m, nullptr, &err);
            CHECK(p != nullptr, "compile matrix pre-fader no chain");
            if (p) {
                const Out y = runConst(*p, 0.5f);
                CHECK(std::fabs(y.o0 - mAux) < 5e-3f,
                      "matrix pre-fader: before master gain");
            }
        }
    }

    // 6d) matrixSrc с ПУСТЫМ слотом: номер слота пробела не сдвигает.
    //      Слот 0 пустой, слот 1 = delay (100 мс → константа на выходе 0).
    //      PRE SLOT 1 (2) → до пустого слота = вход мастера (слышно).
    //      PRE SLOT 2 (3) → до слота 2 (после пустого) = вход мастера (слышно).
    //      PRE SLOT 3 (4) → до пустого слота 3 (после delay) = 0 (тишина).
    {
        EngineModel m;
        baseModel(m, 1);
        m.auxCount.store(1);
        m.auxes[0].active.store(1);
        m.auxes[0].postMaster.store(1);
        m.master.gainDb.value.store(0.0f);
        m.master.slotCount.store(4);
        m.master.slots[1].type = "delay";
        m.master.slots[1].valueCount.store(1);
        m.master.slots[1].values[0].value.store(100.0f);
        m.outs[0].enabled[outSrcMasterL(0)].store(0);
        m.outs[0].enabled[outSrcAux(0)].store(1);
        const float mAux = 0.5f * kPanCenter;
        auto checkSrc = [&](int src, bool audible, const char* msg) {
            m.auxes[0].matrixSrc.store(src);
            auto p = compiler.compile(m, nullptr, &err);
            CHECK(p != nullptr, msg);
            if (!p) return;
            const Out y = runConst(*p, 0.5f);
            if (audible) CHECK(std::fabs(y.o0 - mAux) < 5e-3f, msg);
            else CHECK(std::fabs(y.o0) < 1e-3f, msg);
        };
        checkSrc(2, true,  "blank slot: PRE SLOT 1 (empty) taps master input");
        checkSrc(3, true,  "blank slot: PRE SLOT 2 taps before slot 2's delay");
        checkSrc(4, false, "blank slot: PRE SLOT 3 after delay → silent");
    }

    // 7) СТЕРЕО-AUX: панорама ПОСЫЛА раскладывает L/R (панорама канала
    //    не участвует). Стрео-AUX включается флагом auxes[0].stereo.
    {
        EngineModel m;
        baseModel(m, 1);
        m.auxCount.store(1);
        m.auxes[0].active.store(1);
        m.auxes[0].stereo.store(1);
        m.strips[0].mainSend.store(0);
        m.strips[0].pan.value.store(0.0f);              // канал в центр
        m.strips[0].sends[kAuxBase].value.store(0.0f);
        m.strips[0].sendPan[kAuxBase].value.store(-1.0f); // посыл — крайний левый
        m.strips[0].sendPre[kAuxBase].store(1);
        m.outs[0].enabled[outSrcMasterL(0)].store(0);

        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p != nullptr, "compile send-pan test");
        if (p && p->auxes[0].auxR) {
            runConst(*p, 0.5f);
            const float auxL = p->auxes[0].auxL[kBlock - 1];
            const float auxR = p->auxes[0].auxR[kBlock - 1];
            CHECK(auxL > 0.45f, "send pan hard left reaches aux L");
            CHECK(std::fabs(auxR) < 1e-3f, "no cross-talk into aux R");
        } else {
            CHECK(false, "stereo aux must have auxR buffer");
        }
    }

    // 7b) СТЕРЕО-AUX → ПАРА физвыходов: L и R по отдельным слотам (L → OUT n,
    //     R → OUT n+1). Слот L отдаёт только левый канал, слот R — правый.
    {
        EngineModel m;
        baseModel(m, 1);
        m.auxCount.store(1);
        m.auxes[0].active.store(1);
        m.auxes[0].stereo.store(1);
        m.strips[0].mainSend.store(0);
        m.strips[0].sends[kAuxBase].value.store(0.0f);
        m.strips[0].sendPan[kAuxBase].value.store(-1.0f); // посыл — крайний левый
        m.strips[0].sendPre[kAuxBase].store(1);
        // Выход 0 — AUX L (слот L), выход 1 — AUX R (слот R).
        m.outs[0].enabled[outSrcMasterL(0)].store(0);
        m.outs[1].enabled[outSrcMasterR(0)].store(0);
        m.outs[0].enabled[outSrcAuxL(0)].store(1);
        m.outs[1].enabled[outSrcAuxR(0)].store(1);

        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p != nullptr, "compile stereo aux pair outputs");
        if (p) {
            const Out y = runConst(*p, 0.5f);
            CHECK(y.o0 > 0.45f, "aux L slot reaches OUT 0");
            CHECK(std::fabs(y.o1) < 1e-3f, "aux R slot has no cross-talk");
            CHECK(std::fabs(y.mL) < 1e-4f && std::fabs(y.mR) < 1e-4f,
                  "stereo aux pair does not leak to master");
        }
    }

    // 7) Метр мастера: сигнал канала → мастер → masterPeakDb растёт.
    // Именно это читает индикатор мастера в UI (/api/meters → master.db).
    // Раньше такой проверки не было: «звук есть, а индикатор молчит»
    // нельзя было отличить от ошибки в UI.
    {
        EngineModel m;
        baseModel(m, 1);
        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p != nullptr, "compile master meter");
        if (p) {
            runConst(*p, 0.5f);
            // Сигнал: мгновенный sample-peak > 0.
            CHECK(p->master.masterPeak.load() > 1e-4f, "master meter shows signal");

            // Тишина на входе — мгновенный пик = 0 (метры с ballistics
            // спадают плавно в UI; здесь проверяем фактический sample-peak).
            runConst(*p, 0.0f);
            CHECK(p->master.masterPeak.load() <= 1e-6f, "silent input → master peak 0");
        }
    }

    // 8) Мьют-группа: mute одного участника глушит всю группу.
    {
        EngineModel m;
        baseModel(m, 2);
        // Оба канала читают ВХОД 0: в тесте один входной канал.
        m.strips[1].physInput.store(0);
        // Сначала — без гpуппы и mute: два канала звучат.
        {
            auto p0 = compiler.compile(m, nullptr, &err);
            Out y0 = runConst(*p0, 0.5f);
        }
        m.strips[0].muteGroup.store(0);
        m.strips[1].muteGroup.store(0);
        m.strips[0].mute.store(1);
        m.muteGroupMask.store(1u << 0);   // группа 0 заглушена
        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p != nullptr, "compile mute group");
        if (p) {
            // После ramp в тишину (несколько блоков).
            Out y{};
            for (int i = 0; i < 8; ++i) y = runConst(*p, 0.5f);
            CHECK(std::fabs(y.mL) < 1e-3f, "muted group silences partner channel");

            // Без маски — звучит.
            p->master.muteGroupMask.store(0);
            for (int i = 0; i < 8; ++i) y = runConst(*p, 0.5f);
            CHECK(std::fabs(y.mL) > 0.1f, "cleared group mask restores audio");
        }
    }

    // 9) Правило маршрутизации посылов: сабгруппа → AUX и FX → AUX.
    //    Сигнал канала → сабгруппу, сабгруппа посылает в AUX; AUX не идёт
    //    в мастер (монитор), проверяем его буфер напрямую.
    {
        EngineModel m;
        baseModel(m, 1);
        m.busCount.store(1);
        m.buses[0].active.store(1);
        m.auxCount.store(1);
        m.auxes[0].active.store(1);
        m.auxes[0].stereo.store(0);            // моно-AUX
        auto& s = m.strips[0];
        s.groupAssign.store(0);                // канал → сабгруппа 0
        m.buses[0].sends[kAuxBase].value.store(0.0f);
        m.buses[0].sendPre[kAuxBase].store(0);

        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p != nullptr, "compile bus→aux send");
        if (p) {
            CHECK(p->buses[0].sendCount == 1, "bus send registered in plan");
            CHECK(p->buses[0].sendBus[0] == kAuxBase, "bus send targets AUX index");
            runConst(*p, 0.5f);
            // Моно-AUX: канал в центре → (L+R)/2, затем фейдер AUX 0 дБ.
            // Сабгруппа стерео: по -3 дБ на канал, сумма /2 даёт 0.5*0.707.
            const float aux = p->auxes[0].auxL[kBlock - 1];
            CHECK(std::fabs(aux - 0.5f * kPanCenter) < 5e-3f,
                  "bus post-fader send reaches AUX (mono sum)");
            CHECK(std::fabs(p->masterL[kBlock - 1] - 0.5f * kPanCenter) < 5e-3f,
                  "bus dry still reaches master");
        }
    }

    // 10) FX → AUX: сигнал канала → FX (пост), FX посылает в AUX.
    //     AUX обрабатывается ПОСЛЕ FX (порядок в Plan::run).
    {
        EngineModel m;
        baseModel(m, 1);
        m.fxCount.store(1);
        m.fx[0].active.store(1);
        m.auxCount.store(1);
        m.auxes[0].active.store(1);
        m.auxes[0].stereo.store(0);
        m.strips[0].mainSend.store(0);
        m.strips[0].sends[kFxBase].value.store(0.0f);   // канал → FX
        m.fx[0].sends[kAuxBase].value.store(0.0f);      // FX → AUX
        m.fx[0].sendPre[kAuxBase].store(0);

        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p != nullptr, "compile fx→aux send");
        if (p) {
            CHECK(p->fx[0].sendCount == 1, "fx send registered in plan");
            runConst(*p, 0.5f);
            const float aux = p->auxes[0].auxL[kBlock - 1];
            CHECK(std::fabs(aux - 0.5f * kPanCenter) < 5e-3f,
                  "fx post-fader send reaches AUX");
        }
    }

    // 11) Сабгруппа/FX не могут посылать в не-AUX (валидация плана).
    {
        EngineModel m;
        baseModel(m, 1);
        m.busCount.store(1);
        m.buses[0].active.store(1);
        m.fxCount.store(1);
        m.fx[0].active.store(1);
        // Индекс FX в полях sends сабгруппы — PlanBuild его игнорирует
        // (только kAuxBase..kFxBase), поэтому count остаётся 0.
        m.buses[0].sends[kFxBase].value.store(0.0f);
        m.fx[0].sends[kFxBase].value.store(0.0f);
        auto p = compiler.compile(m, nullptr, &err);
        CHECK(p != nullptr, "compile forbids non-aux send");
        if (p) {
            CHECK(p->buses[0].sendCount == 0, "bus ignores non-AUX send");
            CHECK(p->fx[0].sendCount == 0, "fx ignores non-AUX send");
        }
    }

    if (failures == 0) std::printf("AuxFx: all tests passed\n");
    else std::printf("AuxFx: %d failures\n", failures);
    return failures ? 1 : 0;
}
