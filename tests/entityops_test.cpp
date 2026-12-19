// MIX.G — удаление сущностей: индексы не сдвигаются, ссылки вычищаются.
//
// Главный инвариант: удаление ПОСЛЕДНЕЙ сущности не меняет индексы остальных,
// а все ссылки на удалённую (посылы, группа, матрица выходов) обнуляются.
// Иначе после удаления AUX звук уезжает «в другой монитор».
#include "control/EntityOps.h"
#include "control/Session.h"
#include "plan/PlanCompiler.h"
#include "plan/PlanMatrix.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace mixg;

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); ++failures; } } while (0)

namespace {

void setup(Session& s) {
    EngineModel& m = s.model();
    m.sampleRate = 48000;
    m.period = 64;
    m.stripCount.store(2);
    for (int i = 0; i < 2; ++i) {
        auto& st = m.strips[static_cast<size_t>(i)];
        st.active.store(1);
        st.physInput.store(i);
        st.mainSend.store(1);
    }
    m.auxCount.store(2);
    m.auxes[0].active.store(1); m.auxes[0].name = "MON A";
    m.auxes[1].active.store(1); m.auxes[1].name = "MON B";
    m.fxCount.store(2);
    m.fx[0].active.store(1); m.fx[1].active.store(1);
    m.busCount.store(2);
    m.buses[0].active.store(1); m.buses[1].active.store(1);
    m.outCount.store(2);
    m.outs[0].physOutput.store(0);
    m.outs[1].physOutput.store(1);
    m.outs[1].enabled[outSrcAux(1)].store(1);     // монитор B на выходе 1
    m.bumpRevision();
}

} // namespace

int main() {
    // 1) Удаление последней AUX: ссылки на неё вычищены, первая цела.
    {
        Session s;
        setup(s);
        EngineModel& m = s.model();
        m.strips[0].sends[kAuxBase].value.store(-3.0f);        // в AUX 0
        m.strips[0].sends[kAuxBase + 1].value.store(-6.0f);    // в AUX 1
        m.strips[0].sendPre[kAuxBase + 1].store(1);

        std::string err;
        CHECK(removeLastEntity(s, "aux", err), "remove last aux");
        CHECK(m.auxCount.load() == 1, "aux count decremented");
        CHECK(m.auxes[0].name == "MON A", "remaining aux untouched");
        CHECK(std::fabs(m.strips[0].sends[kAuxBase].value.load() + 3.0f) < 1e-4f,
              "send to remaining aux kept");
        CHECK(m.strips[0].sends[kAuxBase + 1].value.load() <= kSilenceDb,
              "send to removed aux cleared");
        CHECK(m.outs[1].enabled[outSrcAux(1)].load() == 0,
              "output matrix no longer references removed aux");
    }

    // 2) Удаление последней FX — то же для своих ссылок.
    {
        Session s;
        setup(s);
        EngineModel& m = s.model();
        m.strips[1].sends[kFxBase].value.store(-9.0f);        // в FX 0 — остаётся
        m.strips[1].sends[kFxBase + 1].value.store(-4.0f);    // в FX 1 — удаляется

        std::string err;
        CHECK(removeLastEntity(s, "fx", err), "remove last fx");
        CHECK(m.fxCount.load() == 1, "fx count decremented");
        CHECK(m.fx[0].active.load() == 1, "remaining fx untouched");
        CHECK(std::fabs(m.strips[1].sends[kFxBase].value.load() + 9.0f) < 1e-4f,
              "send to remaining fx kept");
        CHECK(m.strips[1].sends[kFxBase + 1].value.load() <= kSilenceDb,
              "send to removed fx cleared");
    }

    // 3) Удаление сабгруппы: каналы уходят в мастер, дочерние шины тоже.
    {
        Session s;
        setup(s);
        EngineModel& m = s.model();
        m.strips[0].groupAssign.store(1);       // CH → BUS 1 (последняя)
        m.strips[1].groupAssign.store(0);       // CH → BUS 0
        m.buses[0].outTarget.store(2);          // BUS 0 → BUS 1

        std::string err;
        CHECK(removeLastEntity(s, "bus", err), "remove last bus");
        CHECK(m.busCount.load() == 1, "bus count decremented");
        CHECK(m.strips[0].groupAssign.load() == -1, "orphan channel goes to master");
        CHECK(m.strips[1].groupAssign.load() == 0, "other channel keeps its group");
        CHECK(m.buses[0].outTarget.load() == 0, "child bus falls back to master");
    }

    // 4) Пустой стек: удалять нечего — честная ошибка, а не тишина.
    {
        Session s;
        setup(s);
        std::string err;
        CHECK(removeLastEntity(s, "aux", err), "first aux removal");
        CHECK(removeLastEntity(s, "aux", err), "second aux removal");
        CHECK(!removeLastEntity(s, "aux", err), "nothing left to remove");
        CHECK(!err.empty(), "error explains why");
    }

    // 5) План после удаления компилируется и маршруты валидны.
    {
        Session s;
        setup(s);
        std::string err;
        CHECK(removeLastEntity(s, "aux", err), "remove aux before compile");

        PlanCompiler c;
        auto p = c.compile(s.model(), nullptr, &err);
        CHECK(p != nullptr, "plan compiles after removal");
        if (p) {
            CHECK(p->auxes.size() == 1, "one aux node left");
            CHECK(p->destL[kAuxBase + 1] == nullptr, "removed aux has no destination");
        }
    }

    // 6) Неизвестный вид — отказ, модель не тронута.
    {
        Session s;
        setup(s);
        std::string err;
        CHECK(!removeLastEntity(s, "monitor", err), "unknown kind rejected");
        CHECK(s.model().auxCount.load() == 2, "model unchanged");
    }

    // 7) MUTEGROUP: явный toggle группы (master.muteGroupN) глушит участников
    //    независимо от их mute-флагов; снятие toggle возвращает звук.
    {
        Session s;
        setup(s);
        s.model().strips[0].muteGroup.store(0);
        s.model().strips[1].muteGroup.store(0);
        // Группа 0: ни один участник не muted — toggle 1 → маска выставляет бит.
        CHECK(s.trySetMasterParam("muteGroup0", 1.0f), "toggle mute group 0 on");
        {
            PlanCompiler c; std::string err;
            auto p = c.compile(s.model(), nullptr, &err);
            CHECK(p != nullptr, "compile with mute group toggle");
            if (p) {
                CHECK((p->master.muteGroupMask.load() & 1u) != 0, "mask bit set by toggle");
            }
        }
        CHECK(s.trySetMasterParam("muteGroup0", 0.0f), "toggle mute group 0 off");
        {
            PlanCompiler c; std::string err;
            auto p = c.compile(s.model(), nullptr, &err);
            CHECK(p != nullptr, "compile after toggle off");
            if (p) CHECK((p->master.muteGroupMask.load() & 1u) == 0, "mask bit cleared");
        }
        CHECK(!s.trySetMasterParam("muteGroup8", 1.0f), "group 8 out of range rejected");
        CHECK(!s.trySetMasterParam("muteGroupX", 1.0f), "bad group name rejected");
    }

    // 8) AUX/FX — тоже участники мьют-групп (не только каналы/шины).
    {
        Session s;
        setup(s);
        s.model().fx[0].muteGroup.store(0);
        s.model().auxes[1].muteGroup.store(0);
        CHECK(s.trySetMasterParam("muteGroup0", 1.0f), "toggle group 0 for aux/fx");
        {
            PlanCompiler c; std::string err;
            auto p = c.compile(s.model(), nullptr, &err);
            CHECK(p != nullptr, "compile with aux/fx mute group");
            if (p) {
                CHECK(p->fx[0].muteGroup.load() == 0, "plan fx node has muteGroup");
                CHECK(p->auxes[1].muteGroup.load() == 0, "plan aux node has muteGroup");
                CHECK((p->master.muteGroupMask.load() & 1u) != 0, "mask set");
            }
        }
        s.trySetMasterParam("muteGroup0", 0.0f);
        {
            PlanCompiler c; std::string err;
            auto p = c.compile(s.model(), nullptr, &err);
            CHECK(p != nullptr, "compile after toggle off");
            if (p) CHECK((p->master.muteGroupMask.load() & 1u) == 0, "mask cleared for aux/fx");
        }
        // fast-path: назначение в группу также отражается на плане (Session::plan).
        CHECK(s.trySetAuxParam(1, "muteGroup", 2.0f), "fast-path aux muteGroup");
        CHECK(s.trySetFxParam(0, "muteGroup", 2.0f), "fast-path fx muteGroup");
        CHECK(s.model().auxes[1].muteGroup.load() == 2, "aux model updated");
        CHECK(s.model().fx[0].muteGroup.load() == 2, "fx model updated");
    }

    if (failures == 0) std::printf("EntityOps: all tests passed\n");
    else std::printf("EntityOps: %d failures\n", failures);
    return failures ? 1 : 0;
}
