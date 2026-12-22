// MIX.G — тест сохранения/загрузки сессии (round-trip).
//
// Проверяем главный контракт: save → load возвращает ровно ту же раскладку,
// включая посылы в AUX/FX, слоты с параметрами, маршрутизацию шин и матрицу
// выходов. Загрузка в "пустую" модель — как после перезапуска движка.
#include "control/Session.h"
#include "control/SessionStore.h"
#include "plan/PlanMatrix.h"
#include "plan/KernelRegistry.h"

#include <nlohmann/json.hpp>

#include <cmath>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

using namespace mixg;

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); ++failures; } } while (0)

namespace {

float v(const Param& p) { return p.value.load(std::memory_order_relaxed); }

// Временный файл в /tmp — тест не трогает пользовательские сессии.
std::string tempPath(const char* name) {
    return std::string("/tmp/mixg_session_test_") + name + ".json";
}

// Собрать «интересную» раскладку: два канала, сабгруппа, AUX, FX,
// посылы, слоты с параметрами, нестандартная маршрутизация выходов.
void buildLayout(Session& s) {
    EngineModel& m = s.model();

    m.stripCount.store(2);
    auto& ch = m.strips[0];
    ch.name = "Kick";
    ch.physInput.store(3);
    ch.faderDb.value.store(-4.5f);
    ch.pan.value.store(-0.25f);
    ch.trimDb.value.store(2.0f);
    ch.mute.store(0);
    ch.solo.store(1);
    ch.mainSend.store(0);
    ch.groupAssign.store(0);
    ch.active.store(1);

    // Слот EQ8 с параметрами и второй слот под bypass.
    // valueCount = n_params ядра (как в реальной модели — иначе миграция
    // расширения ядра при загрузке изменит счётчик и round-trip не сойдётся).
    ch.slots[0].type = "eq8";
    ch.slots[0].bypass.store(0);
    if (const KernelDesc* kd = mixg::findNativeKernel("eq8"))
        ch.slots[0].valueCount.store(static_cast<uint8_t>(std::min<int>(kd->n_params, kMaxKernelParams)));
    ch.slots[0].values[0].value.store(120.0f);
    ch.slots[0].values[1].value.store(3.5f);
    ch.slots[1].type = "gate";
    ch.slots[1].bypass.store(1);
    if (const KernelDesc* kd = mixg::findNativeKernel("gate"))
        ch.slots[1].valueCount.store(static_cast<uint8_t>(std::min<int>(kd->n_params, kMaxKernelParams)));
    ch.slotCount.store(2);

    // Посылы: в сабгруппу 0 (post), в AUX 0 (pre), в FX 0 (post).
    ch.sends[0].value.store(-3.0f);
    ch.sendPre[0].store(0);
    ch.sends[kAuxBase].value.store(-12.0f);
    ch.sendPre[kAuxBase].store(1);
    ch.sends[kFxBase].value.store(-6.0f);
    ch.sendPre[kFxBase].store(0);

    auto& ch2 = m.strips[1];
    ch2.name = "Snare";
    ch2.physInput.store(4);
    ch2.faderDb.value.store(-1.0f);
    ch2.mainSend.store(1);
    ch2.active.store(1);

    m.busCount.store(1);
    auto& bus = m.buses[0];
    bus.name = "Drums";
    bus.faderDb.value.store(-2.0f);
    bus.outTarget.store(0);
    bus.active.store(1);
    bus.slots[0].type = "comp";
    if (const KernelDesc* kd = mixg::findNativeKernel("comp"))
        bus.slots[0].valueCount.store(static_cast<uint8_t>(std::min<int>(kd->n_params, kMaxKernelParams)));
    bus.slotCount.store(1);

    m.auxCount.store(1);
    auto& aux = m.auxes[0];
    aux.name = "MON L";
    aux.faderDb.value.store(-10.0f);
    aux.postMaster.store(0);
    aux.active.store(1);

    m.fxCount.store(1);
    auto& fx = m.fx[0];
    fx.name = "REVERB";
    fx.faderDb.value.store(-8.0f);
    fx.dryDb.value.store(-200.0f);
    fx.toMaster.store(1);
    fx.active.store(1);

    // Выход 0 — только AUX 0 (монитор), выход 1 — мастер R.
    // Модель стартует пустой (0 выходов) — в фикстуре объявляем два.
    m.outCount.store(2);
    for (int o = 0; o < 2; ++o) {
        m.outs[static_cast<size_t>(o)].physOutput.store(o);
        m.outs[static_cast<size_t>(o)].active.store(1);
    }
    m.outs[0].enabled[outSrcMasterL(0)].store(0);
    m.outs[0].enabled[outSrcAux(0)].store(1);
    m.outs[1].enabled[outSrcMasterR(0)].store(1);

    m.master.gainDb.value.store(-2.0f);
    m.master.limiterThresh.value.store(-1.0f);
    m.bumpRevision();
}

} // namespace

int main() {
    const std::string path = tempPath("roundtrip");
    std::error_code ec;
    std::filesystem::remove(path, ec);
    std::filesystem::remove(path + ".bak", ec);

    // --- 1. Сохранение ---
    {
        Session s;
        buildLayout(s);
        std::string err;
        SessionStore store(s);
        CHECK(store.save(path, err), "save succeeds");
        if (!err.empty()) std::printf("save error: %s\n", err.c_str());
        CHECK(std::filesystem::exists(path), "session file written");
    }

    // --- 2. Загрузка в чистую модель ---
    {
        Session s;      // дефолтная сессия: 2 канала, панорама ±0.5
        std::string err;
        SessionStore store(s);
        CHECK(store.load(path, err), "load succeeds");
        if (!err.empty()) std::printf("load error: %s\n", err.c_str());

        EngineModel& m = s.model();
        CHECK(std::string(m.strips[0].name) == "Kick", "strip name restored");
        CHECK(m.strips[0].physInput.load() == 3, "strip input restored");
        CHECK(std::fabs(v(m.strips[0].faderDb) + 4.5f) < 1e-4f, "fader restored");
        CHECK(std::fabs(v(m.strips[0].pan) + 0.25f) < 1e-4f, "pan restored");
        CHECK(std::fabs(v(m.strips[0].trimDb) - 2.0f) < 1e-4f, "trim restored");
        CHECK(m.strips[0].solo.load() == 1, "solo restored");
        CHECK(m.strips[0].mainSend.load() == 0, "main off restored");
        CHECK(m.strips[0].groupAssign.load() == 0, "group assign restored");

        CHECK(m.strips[0].slotCount.load() == 2, "slot count restored");
        CHECK(m.strips[0].slots[0].type == "eq8", "slot 0 type restored");
        CHECK(m.strips[0].slots[0].bypass.load() == 0, "slot 0 bypass restored");
        CHECK(m.strips[0].slots[0].valueCount.load() ==
              (mixg::findNativeKernel("eq8") ? std::min<int>(mixg::findNativeKernel("eq8")->n_params, kMaxKernelParams) : 2),
              "slot 0 value count restored");
        CHECK(std::fabs(v(m.strips[0].slots[0].values[0]) - 120.0f) < 1e-4f, "slot param 0");
        CHECK(std::fabs(v(m.strips[0].slots[0].values[1]) - 3.5f) < 1e-4f, "slot param 1");
        CHECK(m.strips[0].slots[1].type == "gate", "slot 1 type restored");
        CHECK(m.strips[0].slots[1].bypass.load() == 1, "slot 1 bypass restored");

        CHECK(std::fabs(v(m.strips[0].sends[0]) + 3.0f) < 1e-4f, "bus send restored");
        CHECK(m.strips[0].sendPre[0].load() == 0, "bus send post");
        CHECK(std::fabs(v(m.strips[0].sends[kAuxBase]) + 12.0f) < 1e-4f, "aux send restored");
        CHECK(m.strips[0].sendPre[kAuxBase].load() == 1, "aux send pre");
        CHECK(std::fabs(v(m.strips[0].sends[kFxBase]) + 6.0f) < 1e-4f, "fx send restored");

        CHECK(m.busCount.load() == 1, "bus count restored");
        CHECK(std::string(m.buses[0].name) == "Drums", "bus name restored");
        CHECK(m.buses[0].slotCount.load() == 1, "bus slots restored");
        CHECK(m.buses[0].slots[0].type == "comp", "bus slot type restored");

        CHECK(m.auxCount.load() == 1, "aux count restored");
        CHECK(std::string(m.auxes[0].name) == "MON L", "aux name restored");
        CHECK(std::fabs(v(m.auxes[0].faderDb) + 10.0f) < 1e-4f, "aux fader restored");

        CHECK(m.fxCount.load() == 1, "fx count restored");
        CHECK(std::string(m.fx[0].name) == "REVERB", "fx name restored");
        CHECK(std::fabs(v(m.fx[0].dryDb) + 200.0f) < 1e-4f, "fx dry restored");

        CHECK(m.outs[0].enabled[outSrcMasterL(0)].load() == 0, "out0 master L off");
        CHECK(m.outs[0].enabled[outSrcAux(0)].load() == 1, "out0 aux on");
        CHECK(m.outs[1].enabled[outSrcMasterR(0)].load() == 1, "out1 master R on");

        CHECK(std::fabs(v(m.master.gainDb) + 2.0f) < 1e-4f, "master gain restored");
        CHECK(std::fabs(v(m.master.limiterThresh) + 1.0f) < 1e-4f, "master limiter restored");
    }

    // --- 3. Бэкап текущего состояния создан ---
    CHECK(std::filesystem::exists(path + ".bak"), "backup written before load");

    // --- 3b. Раскладка UI живёт в том же файле и не теряется ---
    {
        Session s;
        buildLayout(s);
        std::string err;
        SessionStore store(s);
        const std::string lp = tempPath("layout");
        std::filesystem::remove(lp, ec);

        nlohmann::json doc = { { "version", 1 }, { "activeMode", "mix" },
                               { "screens", nlohmann::json::array() } };
        CHECK(store.save(lp, err, &doc), "save with layout");

        nlohmann::json got;
        CHECK(store.readLayout(lp, got, err), "readLayout finds layout");
        CHECK(got == doc, "layout round-trips unchanged");

        // Сохранение без layout (как кнопкой «Сохранить» поверх сессии)
        // не должно стирать уже лежащую раскладку.
        CHECK(store.save(lp, err, nullptr), "re-save without layout");
        nlohmann::json again;
        CHECK(store.readLayout(lp, again, err) && again == doc,
              "layout survives re-save without layout");

        std::filesystem::remove(lp, ec);
        std::filesystem::remove(lp + ".bak", ec);
    }

    // --- 4. Повторное сохранение даёт идентичный документ (детерминизм) ---
    {
        Session s;
        std::string err;
        SessionStore store(s);
        CHECK(store.load(path, err), "reload succeeds");
        CHECK(store.save(path + ".again", err), "re-save succeeds");

        std::ifstream a(path), b(path + ".again");
        std::string sa((std::istreambuf_iterator<char>(a)), std::istreambuf_iterator<char>());
        std::string sb((std::istreambuf_iterator<char>(b)), std::istreambuf_iterator<char>());
        CHECK(sa == sb, "save(load(x)) == x");
    }

    // --- 5. Битый/чуждый файл отвергается, а не портит модель ---
    {
        Session s;
        const std::string bad = tempPath("badproto");
        std::ofstream(bad) << "{\"proto\": 99, \"strips\": []}\n";
        std::string err;
        SessionStore store(s);
        CHECK(!store.load(bad, err), "foreign proto rejected");
        CHECK(err.find("proto") != std::string::npos, "error mentions proto");
    }

    // --- 4. Миграция расширения ядра: старая сессия с 6 парам. svtpreamp
    // (до добавления dry/wet) должна после загрузки получить 8 — иначе
    // POST /api/slot/param для новых параметров отбрасывается (400). ---
    {
        Session s;
        EngineModel& m = s.model();
        m.stripCount.store(1);
        m.strips[0].name = "Ch";
        m.strips[0].slotCount.store(1);
        SlotModel& sl = m.strips[0].slots[0];
        m.strips[0].active.store(1);
        sl.type = "svtpreamp";
        sl.valueCount.store(6);
        for (int k = 0; k < 6; ++k) sl.values[k].value.store(0.25f, std::memory_order_relaxed);
        std::string err;
        SessionStore store(s);
        const std::string mig = tempPath("migrate");
        std::error_code c;
        std::filesystem::remove(mig, c);
        CHECK(store.save(mig, err), "save old-shape session");
        Session s2;
        SessionStore store2(s2);
        CHECK(store2.load(mig, err), "load old-shape session");
        SlotModel& sl2 = s2.model().strips[0].slots[0];
        CHECK(sl2.valueCount.load() == 8, "svtpreamp valueCount migrated 6 -> 8");
        CHECK(std::fabs(sl2.values[6].value.load() + 80.f) < 1e-3f, "new dry param default = -80 dB");
        CHECK(std::fabs(sl2.values[7].value.load() - 0.f) < 1e-3f, "new wet param default = 0 dB");
        CHECK(std::fabs(sl2.values[0].value.load() - 0.25f) < 1e-4f, "old params kept");
        std::filesystem::remove(mig, c);
        std::filesystem::remove(mig + ".bak", c);
    }

    for (const char* p : { "roundtrip", "badproto" }) {
        std::error_code c;
        std::filesystem::remove(tempPath(p), c);
        std::filesystem::remove(tempPath(p) + ".bak", c);
        std::filesystem::remove(tempPath(p) + ".again", c);
    }

    if (failures == 0) std::printf("Session: all tests passed\n");
    else std::printf("Session: %d failures\n", failures);
    return failures ? 1 : 0;
}
