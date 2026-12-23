// MIX.G — HTTP-роуты микшера: состояние модели, strip/slot/entity/bus/aux/fx,
// маршрутизация, посылы, выходы, сайдчейн. Вынесено из Api::start.
#include "net/ApiMixer.h"

#include "control/Session.h"
#include "control/EntityOps.h"
#include "clap/PluginBridge.h"
#include "plan/KernelRegistry.h"
#include "plan/PlanMatrix.h"
#include "net/SlotSnapshot.h"

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <string>

using json = nlohmann::json;

namespace mixg::api {

void registerMixerRoutes(httplib::Server* svr, Session& session) {
    // GET /api/state — модель сессии (для UI).
    svr->Get("/api/state", [&session](const httplib::Request&, httplib::Response& res) {
        EngineModel& m = session.model();

        // JSON одного слота: тип/байпас/параметры/сайдчейн. Общий для всех
        // сущностей, иначе поля расходятся между каналами и шинами.
        auto slotJson = [](const SlotModel& sm) {
            json sl = { { "type", sm.type }, { "bypass", !!sm.bypass.load() } };
            const int nv = sm.valueCount.load();
            if (nv > 0) {
                json vals = json::array();
                for (int q = 0; q < nv; ++q) vals.push_back(sm.values[q].value.load());
                sl["values"] = std::move(vals);
            }
            sl["valueCount"] = nv;
            sl["sc"] = {
                { "enabled",  !!sm.scEnabled.load() },
                { "source",   sm.scSource.load() },
                { "domain",   sm.scDomain.load() },
                { "key_mode", sm.scKeyMode.load() },
                { "key_freq", sm.scKeyFreq.value.load() },
                { "key_q",    sm.scKeyQ.value.load() },
                { "gain_db",  sm.scGainDb.value.load() }
            };
            return sl;
        };
        auto slotsOf = [&slotJson](const ModelArray<SlotModel, kMaxSlots>& slots, int count) {
            json arr = json::array();
            for (int i = 0; i < count; ++i) arr.push_back(slotJson(slots[i]));
            return arr;
        };

        json strips = json::array();
        const int n = m.stripCount.load();
        for (int i = 0; i < n; ++i) {
            auto& s = m.strips[i];
            json slots = slotsOf(s.slots, s.slotCount.load());
            json sends = json::array();
            for (int b = 0; b < kMaxSends; ++b) {
                const float lvl = s.sends[b].value.load();
                if (lvl <= kSilenceDb) continue;
                sends.push_back({ { "dest", b }, { "level_db", lvl },
                                  { "pre", !!s.sendPre[b].load() },
                                  { "pan", s.sendPan[b].value.load() } });
            }
            strips.push_back({
                { "id", i },
                { "name", s.name },
                { "active", !!s.active.load() },
                { "mute", !!s.mute.load() },
                { "solo", !!s.solo.load() },
                { "phase", !!s.phase.load() },
                { "fader_db", s.faderDb.value.load() },
                { "pan", s.pan.value.load() },
                // trim и inputDb редактируются в CFG: без них UI показывал бы 0
                // и затирал реальные значения при следующем изменении.
                { "trim_db", s.trimDb.value.load() },
                { "input_db", s.inputDb.value.load() },
                { "input_delay_ms", s.inputDelayMs.value.load() },
                { "input", s.physInput.load() },
                { "input_r", s.physInputR.load() },
                { "stereo", !!s.stereo.load() },
                { "group", s.groupAssign.load() },
                { "mute_group", s.muteGroup.load() },
                { "main", !!s.mainSend.load() },
                { "sends", sends },
                { "slots", slots }
            });
        }
        json buses = json::array();
        const int nb = m.busCount.load();
        for (int b = 0; b < nb; ++b) {
            auto& x = m.buses[b];
            json bcSends = json::array();
            for (int d = 0; d < kMaxSends; ++d) {
                const float lvl = x.sends[d].value.load();
                if (lvl <= kSilenceDb) continue;
                bcSends.push_back({ { "dest", d }, { "level_db", lvl },
                                    { "pre", !!x.sendPre[d].load() },
                                    { "pan", x.sendPan[d].value.load() } });
            }
            buses.push_back({
                { "id", b }, { "name", x.name },
                { "active", !!x.active.load() },
                { "mute", !!x.mute.load() },
                { "solo", !!x.solo.load() },
                { "fader_db", x.faderDb.value.load() },
                { "pan", x.pan.value.load() },
                { "mute_group", x.muteGroup.load() },
                { "out_target", x.outTarget.load() },   // 0 = мастер, b+1 = шина
                { "sends", bcSends },
                // Вставки шины — как у каналов: без них UI/нагрузочный стенд
                // не видели цепочку и пытались добавлять слоты заново.
                { "slots", slotsOf(x.slots, x.slotCount.load()) }
            });
        }

        // AUX и FX — отдельные сущности; UI держит их в списках auxes/fx.
        // Слоты отдаём так же, как у каналов: по ним строится EDIT.

        json auxes = json::array();
        for (int a = 0; a < m.auxCount.load(); ++a) {
            auto& x = m.auxes[a];
            auxes.push_back({ { "id", a }, { "name", x.name },
                              { "active", !!x.active.load() },
                              { "mute", !!x.mute.load() },
                              { "mute_group", x.muteGroup.load() },
                              { "post_master", !!x.postMaster.load() },
                              { "matrix_src", static_cast<int>(x.matrixSrc.load()) },
                              { "fader_db", x.faderDb.value.load() },
                              { "pan", x.pan.value.load() },
                              { "stereo", !!x.stereo.load() },
                              { "slots", slotsOf(x.slots, x.slotCount.load()) } });
        }
        json fx = json::array();
        for (int f = 0; f < m.fxCount.load(); ++f) {
            auto& x = m.fx[f];
            json fxSends = json::array();
            for (int d = 0; d < kMaxSends; ++d) {
                const float lvl = x.sends[d].value.load();
                if (lvl <= kSilenceDb) continue;
                fxSends.push_back({ { "dest", d }, { "level_db", lvl },
                                    { "pre", !!x.sendPre[d].load() },
                                    { "pan", x.sendPan[d].value.load() } });
            }
            fx.push_back({ { "id", f }, { "name", x.name },
                           { "active", !!x.active.load() },
                           { "mute", !!x.mute.load() },
                           { "mute_group", x.muteGroup.load() },
                           { "solo", !!x.solo.load() },
                           { "to_master", !!x.toMaster.load() },
                           { "fader_db", x.faderDb.value.load() },
                           { "pan", x.pan.value.load() },
                           { "dry_db", x.dryDb.value.load() },
                           { "sends", fxSends },
                           { "slots", slotsOf(x.slots, x.slotCount.load()) } });
        }

        const Plan* p = session.plan();
        json j = {
            { "strips", strips },
            { "buses", buses },
            { "auxes", auxes },
            { "fx", fx },
            // Мастер: по этим полям UI строит его полосу и настройки.
            { "master", {
                { "gain_db", m.master.gainDb.value.load() },
                { "pan", m.master.pan.value.load() },
                { "limiter_db", m.master.limiterThresh.value.load() },
                { "emergency_mute", !!m.master.emergencyMute.load() },
                { "solo_mute_db", m.master.soloAttnDb.load() },
                { "peak_db", p ? p->master.masterPeakDb.load() : -60.0f },
                { "slots", slotsOf(m.master.slots, m.master.slotCount.load()) }
            } },
            // Моно-мастер (Main M/C, X32): mode 0=off 1=sum 2=diff.
            { "mono_master", {
                { "mode", m.monoMaster.mode.load() },
                { "gain_db", m.monoMaster.gainDb.value.load() },
                { "mute", !!m.monoMaster.mute.load() },
                { "peak_db", p ? p->monoMaster.meterPeakDb.load() : -60.0f },
                { "slots", slotsOf(m.monoMaster.slots, m.monoMaster.slotCount.load()) }
            } },
            { "revision", m.revision.load() },
            { "latency_samples", p ? p->latencySamples : 0 },
            { "solo_count", p ? p->master.soloCount.load() : 0 },
            { "solo_mute_db", m.master.soloAttnDb.load() }
        };
        // MUTEGROUP: явные флаги групп (0..7) и итоговая маска (mute участника | toggle).
        // (поля mute_groups — для экрана MUTEGROUP и чипов в UI)
        {
            const uint32_t tog = m.muteGroupToggle.load(std::memory_order_relaxed);
            const uint32_t mask = m.muteGroupMask.load(std::memory_order_relaxed) | tog;
            json groups = json::array();
            for (int g = 0; g < 8; ++g) {
                json members = json::array();
                for (int i = 0; i < m.stripCount.load(); ++i)
                    if (m.strips[static_cast<size_t>(i)].muteGroup.load() == g)
                        members.push_back({ { "kind", "strip" }, { "id", i } });
                for (int b = 0; b < m.busCount.load(); ++b)
                    if (m.buses[static_cast<size_t>(b)].muteGroup.load() == g)
                        members.push_back({ { "kind", "bus" }, { "id", b } });
                for (int a = 0; a < m.auxCount.load(); ++a)
                    if (m.auxes[static_cast<size_t>(a)].muteGroup.load() == g)
                        members.push_back({ { "kind", "aux" }, { "id", a } });
                for (int f = 0; f < m.fxCount.load(); ++f)
                    if (m.fx[static_cast<size_t>(f)].muteGroup.load() == g)
                        members.push_back({ { "kind", "fx" }, { "id", f } });
                groups.push_back({ { "id", g },
                                   { "toggle", ((tog >> g) & 1u) != 0 },
                                   { "muted", ((mask >> g) & 1u) != 0 },
                                   { "members", members } });
            }
            j["mute_groups"] = groups;
        }
        // Выходы (для CFG AUX: задержка выхода) — id/phys/enabled/delay_ms.
        {
            json outs = json::array();
            for (int o = 0; o < m.outCount.load(); ++o) {
                const auto& out = m.outs[static_cast<size_t>(o)];
                json en = json::array();
                for (int s = 0; s < kMaxOutSrc; ++s)
                    en.push_back(out.enabled[s].load(std::memory_order_relaxed) ? 1 : 0);
                outs.push_back({ { "id", o }, { "phys", out.physOutput.load(std::memory_order_relaxed) },
                                 { "enabled", en },
                                 { "delay_ms", out.delayMs.value.load(std::memory_order_relaxed) } });
            }
            j["outs"] = outs;
        }
        res.set_content(j.dump(), "application/json");
    });

    // POST /api/param — быстрые параметры (atomic, без пересборки плана).
    // Форма: {"target":"strip"|"bus"|"master", "ch":N, "param":"faderDb", "value":-6}
    svr->Post("/api/param", [&session](const httplib::Request& req, httplib::Response& res) {
        json j;
        try { j = json::parse(req.body); }
        catch (const std::exception&) { res.status = 400; return; }

        const std::string target = j.value("target", "strip");
        const std::string p      = j.value("param", "");
        const float       v      = j.value("value", 0.0f);
        const int         ch     = j.value("ch", 0);

        bool ok = false;
        if (target == "strip")       ok = session.trySetStripParam(ch, p, v);
        else if (target == "bus")    ok = session.trySetBusParam(ch, p, v);
        else if (target == "aux")    ok = session.trySetAuxParam(ch, p, v);
        else if (target == "fx")     ok = session.trySetFxParam(ch, p, v);
        else if (target == "master") ok = session.trySetMasterParam(p, v);
        else if (target == "monomaster") ok = session.trySetMonoMasterParam(p, v);

        if (!ok) {
            res.status = 400;
            res.set_content(R"({"ok":false,"error":"unknown target/param"})", "application/json");
            return;
        }
        res.set_content(R"({"ok":true})", "application/json");
    });

    // POST /api/strip/add  {"name":"Kick","input":2}
    svr->Post("/api/strip/add", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            EngineModel& m = session.model();
            int idx = -1;
            for (int i = 0; i < kMaxStrips; ++i) if (!m.strips[i].active.load()) { idx = i; break; }
            if (idx < 0) { res.status = 400; res.set_content(R"({"error":"max strips"})", "application/json"); return; }
            auto& s = m.strips[idx];
            // Канал мог быть удалён ранее — начинаем с чистого листа, иначе
            // у «нового» канала остались бы чужие слоты и маршрут.
            for (int k = 0; k < kMaxSlots; ++k) {
                s.slots[k].type.clear();
                s.slots[k].pluginId.clear();
                s.slots[k].valueCount.store(0);
                s.slots[k].bypass.store(0);
                s.slots[k].resetSidechain();
            }
            s.slotCount.store(0);
            for (int b = 0; b < kMaxSends; ++b) {
                s.sends[b].value.store(kSendOffDb);
                s.sendPre[b].store(0);
            }
            s.name = j.value("name", "CH " + std::to_string(idx + 1));
            // Вход НЕ назначается автоматом (только если явно задан input).
            s.physInput.store(j.value("input", -1));
            s.physInputR.store(j.value("input_r", -1));
            // Моно/стерео при создании (стерео = два соседних входа N, N+1).
            s.stereo.store(j.value("stereo", false) ? 1 : 0, std::memory_order_relaxed);
            s.active.store(1);
            s.mainSend.store(1);
            s.groupAssign.store(-1);
            s.mute.store(0);
            s.solo.store(0);
            s.phase.store(0);
            s.trimDb.value.store(0.0f);
            s.inputDb.value.store(0.0f);
            s.inputDelayMs.value.store(0.0f);
            s.faderDb.value.store(0.0f);
            s.pan.value.store(0.0f);
            m.stripCount.store(idx + 1);
            m.bumpRevision();
            session.requestRecompile();
            json r = { { "ok", true }, { "index", idx } };
            res.set_content(r.dump(), "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // POST /api/out/add {"phys":17} — новый физический выход (пустой, без
    // назначенных источников). Каналы/выходы создаёт пользователь.
    svr->Post("/api/out/add", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body.empty() ? "{}" : req.body);
            EngineModel& m = session.model();
            int idx = -1;
            for (int i = 0; i < kMaxOuts; ++i) if (!m.outs[i].active.load()) { idx = i; break; }
            if (idx < 0) { res.status = 400; res.set_content(R"({"error":"max outs"})", "application/json"); return; }
            auto& out = m.outs[static_cast<size_t>(idx)];
            out.physOutput.store(j.value("phys", idx));
            out.active.store(1);
            for (int e = 0; e < kMaxMatrixSrc; ++e) out.enabled[e].store(0);
            m.outCount.store(idx + 1);
            m.bumpRevision();
            session.requestRecompile();
            json r = { { "ok", true }, { "index", idx } };
            res.set_content(r.dump(), "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // POST /api/strip/remove {"ch":0}
    svr->Post("/api/strip/remove", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            EngineModel& m = session.model();
            const int ch = j.value("ch", -1);
            if (ch < 0 || ch >= kMaxStrips) { res.status = 400; return; }
            m.strips[ch].active.store(0);
            m.strips[ch].physInput.store(-1);
            m.strips[ch].physInputR.store(-1);
            m.strips[ch].stereo.store(0);
            m.strips[ch].mute.store(0);
            m.strips[ch].solo.store(0);
            m.strips[ch].slotCount.store(0);
            for (int k = 0; k < kMaxSlots; ++k) {
                m.strips[ch].slots[k].type.clear();
                m.strips[ch].slots[k].pluginId.clear();
                m.strips[ch].slots[k].valueCount.store(0);
            }
            for (int b = 0; b < kMaxSends; ++b) {
                m.strips[ch].sends[b].value.store(kSendOffDb);
                m.strips[ch].sendPre[b].store(0);
            }
            // Если удалили хвостовой канал — сжимаем счётчик (id остальных не меняются).
            while (m.stripCount.load() > 0 &&
                   !m.strips[static_cast<size_t>(m.stripCount.load() - 1)].active.load())
                m.stripCount.store(m.stripCount.load() - 1);
            m.bumpRevision();
            session.requestRecompile();
            res.set_content(R"({"ok":true})", "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // POST /api/slot/add {"ch":0,"type":"eq8","kind":"strip|bus|aux|fx"}
    // kind по умолчанию strip — старые клиенты продолжают работать.
    svr->Post("/api/slot/add", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            EngineModel& m = session.model();
            const int ch = j.value("ch", -1);
            const std::string kind = j.value("kind", "strip");
            const std::string type = j.value("type", "");
            if (ch < 0 || type.empty()) {
                res.status = 400;
                res.set_content(json{{ "ok", false },
                    { "error", "slot/add: ch и type обязательны" }}.dump(), "application/json");
                return;
            }
            if (!hasKernel(type.c_str())) {
                json e = { { "ok", false }, { "error", "unknown kernel type " + type } };
                res.status = 400;
                res.set_content(e.dump(), "application/json");
                return;
            }

            // Все сущности имеют одинаковый набор слотов — выбираем по kind.
            auto ref = session.slotRef(kind, ch);
            if (!ref.slots) {
                res.status = 400;
                res.set_content(json{{ "ok", false },
                    { "error", "slot/add: сущность не найдена (kind=" + kind +
                                 ", ch=" + std::to_string(ch) +
                                 "). Обновите состояние UI." }}.dump(), "application/json");
                return;
            }

            const int n = ref.count->load();
            if (n >= kMaxSlots && !j.contains("slot")) {
                res.status = 400;
                res.set_content(json{{ "ok", false },
                    { "error", "max slots (" + std::to_string(kMaxSlots) + ")" }}.dump(),
                    "application/json");
                return;
            }
            // Позиция: явный "slot" (пользователь добавляет в конкретное место)
            // или первый свободный слот.
            auto& slots = *ref.slots;
            int pos = j.value("slot", -1);
            if (pos < 0) {
                for (int i = 0; i < kMaxSlots; ++i) {
                    if (i < n && !slots[i].type.empty()) continue;
                    pos = i; break;
                }
            }
            if (pos < 0 || pos >= kMaxSlots) {
                res.status = 400;
                res.set_content(json{{ "ok", false },
                    { "error", "slot/add: неверный слот " + std::to_string(pos) }}.dump(),
                    "application/json");
                return;
            }
            SlotModel& slot = slots[pos];
            slot.type = type;
            slot.pluginId.clear();
            slot.bypass.store(0);
            slot.resetSidechain();
            // Дефолтные значения ядра → в модель, чтобы UI сразу показывал
            // реальные позиции ручек и мог их менять без «прыжка».
            const KernelDesc* kd = findNativeKernel(type.c_str());
            int nv = 0;
            if (kd) {
                nv = std::min<int>(kd->n_params, kMaxKernelParams);
                for (int q = 0; q < nv; ++q)
                    slot.values[q].value.store(kd->params[q].def, std::memory_order_relaxed);
            }
            slot.valueCount.store(static_cast<uint8_t>(nv));
            // count — не меньше позиции+1 (позиции выше сохраняются).
            if (pos + 1 > n) ref.count->store(pos + 1);
            m.bumpRevision();
            session.requestRecompile();
            res.set_content(json{ { "ok", true }, { "slot", pos } }.dump(), "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // POST /api/slot/bypass {"ch":0,"kind":"strip","slot":1,"bypass":true}
    svr->Post("/api/slot/bypass", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            const int ch   = j.value("ch", -1);
            const int slot = j.value("slot", -1);
            const std::string kind = j.value("kind", "strip");
            const bool on = j.value("bypass", true);

            auto ref = session.slotRef(kind, ch);
            if (!ref.slots || slot < 0 || slot >= ref.count->load()) { res.status = 400; return; }
            (*ref.slots)[slot].bypass.store(on ? 1 : 0, std::memory_order_relaxed);

            // Bypass — параметр узла, топология не меняется: без пересборки.
            // Пишем напрямую в ChainNode — это атомик, RT читает его на блоке.
            if (Plan* p = session.planForWrite()) {
                ChainNode* start = nullptr;
                int count = 0;
                if (kind == "strip" && ch < p->strips.size()) {
                    start = p->strips[ch].chain; count = p->strips[ch].chainCount;
                } else if (kind == "bus" && ch < p->buses.size()) {
                    start = p->buses[ch].chain;  count = p->buses[ch].chainCount;
                } else if (kind == "aux" && ch < p->auxes.size()) {
                    start = p->auxes[ch].chain;  count = p->auxes[ch].chainCount;
                } else if (kind == "fx" && ch < p->fx.size()) {
                    start = p->fx[ch].chain;     count = p->fx[ch].chainCount;
                } else if (kind == "master") {
                    start = p->master.chain;      count = p->master.chainCount;
                }
                const int pos = session.chainIndexForSlot(kind, ch, slot);
                if (start && pos >= 0 && pos < count)
                    start[pos].bypass.store(on, std::memory_order_relaxed);
            }
            res.set_content(R"({"ok":true})", "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // POST /api/slot/param {"ch":0,"kind":"strip","slot":0,"param":3,"value":6}
    // Значение — в user-единицах. Изменение структуры не делает: но если ядро
    // добавило/сняло задержку, нужна пересборка (PDC).
    svr->Post("/api/slot/param", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            const int ch   = j.value("ch", -1);
            const int idx  = j.value("slot", -1);
            const int par  = j.value("param", -1);
            const std::string kind = j.value("kind", "strip");
            const float value = j.value("value", 0.0f);
            // par — для натива индекс (≤ kMaxKernelParams), для CLAP — clap_id,
            // а он произвольный и в тот предел не гарантированно влезает.
            if (ch < 0 || idx < 0 || par < 0) { res.status = 400; return; }

            auto ref = session.slotRef(kind, ch);
            if (!ref.slots || idx >= ref.count->load()) { res.status = 400; return; }

            SlotModel& slot = (*ref.slots)[idx];

            // Нативное ядро: параметр по индексу, клампим по ParamDesc.
            // CLAP: параметр по clap_id через живой экземпляр плагина.
            const KernelDesc* kd = findNativeKernel(slot.type.c_str());
            if (!kd) {
                if (!isClapSlotType(slot.type.c_str())) { res.status = 400; return; }
                clap::Instance* inst = nullptr;
                if (Plan* p = session.planForWrite()) {
                    ChainNode* node = nullptr;
                    int count = 0;
                    if (kind == "strip" && ch < p->strips.size()) {
                        node = p->strips[ch].chain; count = p->strips[ch].chainCount;
                    } else if (kind == "bus" && ch < p->buses.size()) {
                        node = p->buses[ch].chain;  count = p->buses[ch].chainCount;
                    } else if (kind == "aux" && ch < p->auxes.size()) {
                        node = p->auxes[ch].chain;  count = p->auxes[ch].chainCount;
                    } else if (kind == "fx" && ch < p->fx.size()) {
                        node = p->fx[ch].chain;     count = p->fx[ch].chainCount;
                    }
                    if (node && idx < count) inst = clap::instanceOf(node[idx].state);
                }
                if (!inst) { res.status = 409; res.set_content(R"({"error":"plugin not loaded"})", "application/json"); return; }
                const auto& plist = inst->params();
                if (par < 0 || par >= static_cast<int>(plist.size())) { res.status = 400; return; }
                const auto& pi = plist[static_cast<size_t>(par)];
                const double clamped = std::clamp(static_cast<double>(value), pi.min, pi.max);
                inst->setParam(pi.id, clamped);
                json r = { { "ok", true }, { "value", clamped }, { "id", pi.id } };
                res.set_content(r.dump(), "application/json");
                return;
            }
            if (par >= kd->n_params) { res.status = 400; return; }
            if (par >= slot.valueCount.load()) { res.status = 400; return; }
            const ParamDesc& pd = kd->params[par];
            // Клампим в user-единицах по ParamDesc + канон-значение для
            // дискретных параметров (order 0..2, type 0..6 — целое).
            float clamped = std::clamp(value, pd.min, pd.max);
            if (pd.kind == 1) clamped = std::clamp(std::round(clamped), pd.min, pd.max);

            // Модель — источник истины для пересборок и сохранения сессии.
            slot.values[par].value.store(clamped, std::memory_order_relaxed);
            slot.values[par].stamp.fetch_add(1, std::memory_order_relaxed);

            // НЕ пересобираем план: параметры ядра применяются на месте через
            // fast-path (applyModelParams → desc->set). Полная пересборка на
            // каждый шаг ручки создавала новый фильтр с нулевым состоянием —
            // это и давало скрип при движении GAIN.
            // Исключение — параметры, меняющие latency ядра (задержка пути → PDC
            // считается в compile и не обновляется fast-path’ом):
            //   rcomp  — pre_comp (look-ahead задержка аудио),
            //   delay  — time/sync/div (величина задержки).
            session.applyFastPath();
            {
                const char* t = slot.type.c_str();
                const bool latParam =
                    (std::strcmp(t, "rcomp") == 0 && par == 4) ||
                    (std::strcmp(t, "delay") == 0 && (par == 0 || par == 1 || par == 2));
                if (latParam) {
                    session.requestRecompile();
                }
            }

            json r = { { "ok", true }, { "value", clamped } };
            res.set_content(r.dump(), "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // POST /api/slot/move {"ch":0,"kind":"strip","from":0,"to":2}
    // Перестановка слота: порядок обработки меняется, поэтому пересборка.
    svr->Post("/api/slot/move", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            EngineModel& m = session.model();
            const int ch   = j.value("ch", -1);
            const int from = j.value("from", -1);
            const int to   = j.value("to", -1);
            const std::string kind = j.value("kind", "strip");

            auto ref = session.slotRef(kind, ch);
            if (!ref.slots) { res.status = 400; return; }
            const int n = ref.count->load();
            if (from < 0 || from >= n || to < 0 || to >= n || from == to) { res.status = 400; return; }

            // Сдвиг на месте: параметры и CLAP-состояние едут вместе со слотом.
            auto& sl = *ref.slots;
            if (from < to) {
                const SlotSnapshot tmp = snapshotSlot(sl[from]);
                for (int i = from; i < to; ++i) copySlot(sl[i], sl[i + 1]);
                restoreSlot(sl[to], tmp);
            } else {
                const SlotSnapshot tmp = snapshotSlot(sl[from]);
                for (int i = from; i > to; --i) copySlot(sl[i], sl[i - 1]);
                restoreSlot(sl[to], tmp);
            }
            m.bumpRevision();
            session.requestRecompile();
            res.set_content(R"({"ok":true})", "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // POST /api/slot/remove {"ch":0,"kind":"strip","slot":1}
    // Очистка слота НА МЕСТЕ: слот остаётся пустым, остальные НЕ сдвигаются
    // (слоты — фиксированные позиции обработки, а не уплотняемый список).
    svr->Post("/api/slot/remove", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            EngineModel& m = session.model();
            const int ch   = j.value("ch", -1);
            const int slot = j.value("slot", -1);
            const std::string kind = j.value("kind", "strip");

            auto ref = session.slotRef(kind, ch);
            if (!ref.slots) { res.status = 400; return; }
            const int n = ref.count->load();
            if (slot < 0 || slot >= n) { res.status = 400; return; }

            // Очищаем ТОЛЬКО этот слот; count не уменьшаем и не сдвигаем.
            auto& slots = *ref.slots;
            SlotModel& s = slots[slot];
            s.type.clear();
            s.pluginId.clear();
            s.bypass.store(0, std::memory_order_relaxed);
            s.resetSidechain();
            s.valueCount.store(0, std::memory_order_relaxed);
            m.bumpRevision();
            session.requestRecompile();
            res.set_content(R"({"ok":true})", "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // POST /api/entity/update {"kind":"strip","ch":0,"name":"Kick","color":"--a2",
    //                          "input":2,"group":0,"main":true}
    // Метаданные сущности: имя/цвет хранятся только в модели и не трогают DSP,
    // вход/группа меняют маршрутизацию → пересборка.
    svr->Post("/api/entity/update", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            EngineModel& m = session.model();
            const std::string kind = j.value("kind", "strip");
            const int ch = j.value("ch", -1);
            bool structural = false;

            if (kind == "strip") {
                if (ch < 0 || ch >= m.stripCount.load()) { res.status = 400; return; }
                StripModel& s = m.strips[static_cast<size_t>(ch)];
                if (j.contains("name"))  s.name = j.value("name", s.name);
                if (j.contains("input")) {
                    const int inp = j.value("input", -1);
                    // Вход: физканал 0..kMaxDevIn-1 или виртуальный вход плеера
                    // kPlayerInBase..kPlayerInLimit-1 (см. control/Player.h).
                    const bool isDev = (inp >= -1 && inp < kMaxDevIn);
                    const bool isPlayer = (inp >= kPlayerInBase && inp < kPlayerInLimit);
                    if (!isDev && !isPlayer) { res.status = 400; return; }
                    s.physInput.store(inp, std::memory_order_relaxed);
                    structural = true;
                }
                if (j.contains("input_r")) {
                    // Правый вход стерео-канала (L = input, R = input_r).
                    // -1 = авто (input+1).
                    const int inp = j.value("input_r", -1);
                    const bool isDev = (inp == -1) || (inp >= 0 && inp < kMaxDevIn);
                    const bool isPlayer = (inp >= kPlayerInBase && inp < kPlayerInLimit);
                    if (!isDev && !isPlayer) { res.status = 400; return; }
                    s.physInputR.store(inp, std::memory_order_relaxed);
                    structural = true;
                }
                if (j.contains("group")) {
                    const int g = j.value("group", -1);
                    if (g < -1 || g >= m.busCount.load()) { res.status = 400; return; }
                    s.groupAssign.store(g, std::memory_order_relaxed);
                    structural = true;
                }
                if (j.contains("main"))
                    s.mainSend.store(j.value("main", true) ? 1 : 0, std::memory_order_relaxed);
                if (j.contains("mute_group")) {
                    const int g = j.value("mute_group", -1);
                    s.muteGroup.store(g, std::memory_order_relaxed);
                    // Назначение в группу — fast-path: пишем и в живой план,
                    // stripTargets читает именно УЗЕЛ ПЛАНА (muteGroup).
                    if (Plan* p = session.planForWrite(); p && ch < p->strips.size())
                        p->strips[ch].muteGroup.store(g, std::memory_order_relaxed);
                }
                if (j.contains("phase")) {
                    const bool ph = j.value("phase", false);
                    s.phase.store(ph ? 1 : 0, std::memory_order_relaxed);
                    // Фаза — fast-path параметр: применяем без пересборки.
                    if (Plan* p = session.planForWrite(); p && ch < p->strips.size())
                        p->strips[ch].phase.store(ph ? 1 : 0, std::memory_order_relaxed);
                }
                if (j.contains("stereo")) {
                    // Смена моно/стерео меняет источник (2 входа) и физический
                    // layout буферов → структурная пересборка плана.
                    s.stereo.store(j.value("stereo", false) ? 1 : 0, std::memory_order_relaxed);
                    structural = true;
                }
                if (j.contains("trim_db")) {
                    const float v = j.value("trim_db", 0.0f);
                    s.trimDb.value.store(v, std::memory_order_relaxed);
                    if (Plan* p = session.planForWrite(); p && ch < p->strips.size())
                        p->strips[ch].trimDb.store(v, std::memory_order_relaxed);
                }
                if (j.contains("input_db")) {
                    const float v = j.value("input_db", 0.0f);
                    s.inputDb.value.store(v, std::memory_order_relaxed);
                    if (Plan* p = session.planForWrite(); p && ch < p->strips.size())
                        p->strips[ch].inputDb.store(v, std::memory_order_relaxed);
                }
                if (j.contains("input_delay_ms")) {
                    // Задержка входа применяется в buildStrip (сэмплы) →
                    // нужна пересборка плана.
                    float v = j.value("input_delay_ms", 0.0f);
                    if (v < 0.0f) v = 0.0f;
                    if (v > kMaxInputDelayMs) v = kMaxInputDelayMs;
                    s.inputDelayMs.value.store(v, std::memory_order_relaxed);
                    structural = true;
                }
            } else if (kind == "bus" || kind == "aux" || kind == "fx") {
                std::string* name = nullptr;
                if (kind == "bus" && ch >= 0 && ch < m.busCount.load())
                    name = &m.buses[static_cast<size_t>(ch)].name;
                else if (kind == "aux" && ch >= 0 && ch < m.auxCount.load())
                    name = &m.auxes[static_cast<size_t>(ch)].name;
                else if (kind == "fx" && ch >= 0 && ch < m.fxCount.load())
                    name = &m.fx[static_cast<size_t>(ch)].name;
                if (!name) { res.status = 400; return; }
                if (j.contains("name")) *name = j.value("name", *name);

                if (kind == "aux" && j.contains("post_master")) {
                    const bool pm = j.value("post_master", false);
                    m.auxes[static_cast<size_t>(ch)].postMaster.store(pm ? 1 : 0, std::memory_order_relaxed);
                    // Fast-path: RT-поток читает postMaster из узла ПЛАНА
                    // (Plan::run), а не из модели. Без этой записи переключение
                    // через /api/entity/update не действовало до пересборки.
                    if (Plan* p = session.planForWrite(); p && ch < static_cast<int>(p->auxes.size()))
                        p->auxes[static_cast<size_t>(ch)].postMaster.store(pm ? 1 : 0, std::memory_order_relaxed);
                }
                if (kind == "aux" && j.contains("matrix_src")) {
                    const int src = j.value("matrix_src", 0);
                    const uint8_t v = static_cast<uint8_t>(src < 0 ? 0 : (src > 9 ? 9 : src));
                    m.auxes[static_cast<size_t>(ch)].matrixSrc.store(v, std::memory_order_relaxed);
                    if (Plan* p = session.planForWrite(); p && ch < static_cast<int>(p->auxes.size()))
                        p->auxes[static_cast<size_t>(ch)].matrixSrc.store(v, std::memory_order_relaxed);
                }
                if (kind == "aux" && j.contains("stereo")) {
                    // mono ↔ stereo: у моно-AUX нет правого буфера →
                    // нужно пересобрать план.
                    m.auxes[static_cast<size_t>(ch)].stereo.store(
                        j.value("stereo", false) ? 1 : 0, std::memory_order_relaxed);
                    structural = true;
                }
                if (kind == "fx" && j.contains("to_master"))
                    m.fx[static_cast<size_t>(ch)].toMaster.store(
                        j.value("to_master", true) ? 1 : 0, std::memory_order_relaxed);
                if (kind == "bus" && j.contains("bus_out")) {
                    const int t = j.value("bus_out", -1);
                    m.buses[static_cast<size_t>(ch)].outTarget.store(t < 0 ? 0 : t + 1);
                    structural = true;
                }
                if (kind == "bus" && j.contains("mute_group")) {
                    const int g = j.value("mute_group", -1);
                    m.buses[static_cast<size_t>(ch)].muteGroup.store(g, std::memory_order_relaxed);
                    if (Plan* p = session.planForWrite(); p && ch < static_cast<int>(p->buses.size()))
                        p->buses[ch].muteGroup.store(g, std::memory_order_relaxed);
                }
                if (kind == "aux" && j.contains("mute_group")) {
                    const int g = j.value("mute_group", -1);
                    m.auxes[static_cast<size_t>(ch)].muteGroup.store(g, std::memory_order_relaxed);
                    if (Plan* p = session.planForWrite(); p && ch < static_cast<int>(p->auxes.size()))
                        p->auxes[ch].muteGroup.store(g, std::memory_order_relaxed);
                }
                if (kind == "fx" && j.contains("mute_group")) {
                    const int g = j.value("mute_group", -1);
                    m.fx[static_cast<size_t>(ch)].muteGroup.store(g, std::memory_order_relaxed);
                    if (Plan* p = session.planForWrite(); p && ch < static_cast<int>(p->fx.size()))
                        p->fx[ch].muteGroup.store(g, std::memory_order_relaxed);
                }
            } else { res.status = 400; return; }

            m.bumpRevision();
            if (structural) session.requestRecompile();
            else session.recountMuteGroups();
            res.set_content(R"({"ok":true})", "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // POST /api/entity/remove {"kind":"aux"} — удалить ПОСЛЕДНЮЮ сущность вида.
    // Только последнюю: ссылки на индексы (посылы, группы) не сдвигаются.
    svr->Post("/api/entity/remove", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            const std::string kind = j.value("kind", "");
            std::string err;
            if (!removeLastEntity(session, kind, err)) {
                res.status = 400;
                json e = { { "ok", false }, { "error", err } };
                res.set_content(e.dump(), "application/json");
                return;
            }
            res.set_content(R"({"ok":true})", "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // POST /api/bus/add {"name":"Drums"} — новая шина.
    svr->Post("/api/bus/add", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            EngineModel& m = session.model();
            const int idx = m.busCount.load();
            if (idx >= kMaxBuses) {
                res.status = 400;
                res.set_content(json{{ "ok", false },
                    { "error", "Лимит сабгрупп: " + std::to_string(kMaxBuses) }}.dump(),
                    "application/json");
                return;
            }
            auto& b = m.buses[static_cast<size_t>(idx)];
            b.name = j.value("name", "BUS " + std::to_string(idx + 1));
            b.active.store(1);
            b.outTarget.store(0);      // в мастер
            b.addToMaster.store(1);
            b.faderDb.value.store(0.0f);
            m.busCount.store(idx + 1);
            m.bumpRevision();
            session.requestRecompile();
            json r = { { "ok", true }, { "index", idx } };
            res.set_content(r.dump(), "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // POST /api/route — источник: strip | bus | fx (у AUX посылов нет).
    //   {strip:N, group:G}                     — main канала в сабгруппу (-1 = мастер)
    //   {strip:N, send:B, level_db, pre}       — посыл канала по индексу пространства
    //   {strip:N, aux:A, level_db, pre, send_pan} — посыл канала в AUX
    //   {strip:N, fx:F,  level_db, send_pan}   — посыл канала в FX
    //   {bus:B,   aux:A, level_db, pre, send_pan} — посыл сабгруппы в AUX
    //   {fx:F,    aux:A, level_db, pre, send_pan} — посыл FX в AUX
    //   {bus:B,   bus_out:T}                   — назначение шины (-1=мастер, b=шина)
    svr->Post("/api/route", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            EngineModel& m = session.model();

            // -- источник: strip (по умолчанию) / bus / fx --
            enum SrcKind { kStrip, kBus, kFx };
            SrcKind kind = kStrip;
            int ch = j.value("strip", -1);
            if (j.contains("strip")) { kind = kStrip; }
            else if (j.contains("bus")) { kind = kBus; ch = j.value("bus", -1); }
            else if (j.contains("fx"))  { kind = kFx;  ch = j.value("fx", -1); }
            if (ch < 0) { res.status = 400; return; }

            // Найдём хранилища sends для данного источника.
            ModelArray<Param, kMaxSends>* sendsArr  = nullptr;
            ModelArray<Param, kMaxSends>* sendPanArr = nullptr;
            std::atomic<uint8_t>* sendPreArr = nullptr;
            if (kind == kStrip) {
                if (ch >= m.stripCount.load()) { res.status = 400; return; }
                auto& s = m.strips[static_cast<size_t>(ch)];
                sendsArr = &s.sends; sendPanArr = &s.sendPan; sendPreArr = s.sendPre;
            } else if (kind == kBus) {
                if (ch >= m.busCount.load()) { res.status = 400; return; }
                auto& s = m.buses[static_cast<size_t>(ch)];
                sendsArr = &s.sends; sendPanArr = &s.sendPan; sendPreArr = s.sendPre;
            } else {
                if (ch >= m.fxCount.load()) { res.status = 400; return; }
                auto& s = m.fx[static_cast<size_t>(ch)];
                sendsArr = &s.sends; sendPanArr = &s.sendPan; sendPreArr = s.sendPre;
            }
            auto& sends   = *sendsArr;
            auto& sendPan = *sendPanArr;

            if (j.contains("group")) {
                if (kind != kStrip) { res.status = 400; return; }
                auto& s = m.strips[static_cast<size_t>(ch)];
                const int g = j.value("group", -1);
                if (g >= m.busCount.load()) { res.status = 400; return; }
                s.groupAssign.store(g);
                m.bumpRevision();
                session.requestRecompile();   // меняет топологию → пересборка
            }
            else if (j.contains("bus_out")) {
                if (kind != kBus) { res.status = 400; return; }
                const int target = j.value("bus_out", -1);
                m.buses[static_cast<size_t>(ch)].outTarget.store(target < 0 ? 0 : target + 1);
                m.bumpRevision();
                session.requestRecompile();
            }
            else if (j.contains("aux") || j.contains("fx") || j.contains("send")) {
                // Посыл. Индекс назначения в едином пространстве Types.h.
                int b = -1;
                bool wantPreDefault = false;
                if (j.contains("send")) {
                    // Только канал: произвольный индекс в пространстве назначений.
                    if (kind != kStrip) { res.status = 400; return; }
                    b = j.value("send", -1);
                    if (b < 0 || b >= kMaxDestBuses) { res.status = 400; return; }
                } else if (j.contains("aux")) {
                    const int a = j.value("aux", -1);
                    if (a < 0 || a >= m.auxCount.load()) { res.status = 400; return; }
                    b = kAuxBase + a;
                    wantPreDefault = (kind == kStrip);
                } else { // fx
                    if (kind != kStrip) { res.status = 400; return; }  // в FX — только канал
                    const int f = j.value("fx", -1);
                    if (f < 0 || f >= m.fxCount.load()) { res.status = 400; return; }
                    b = kFxBase + f;
                }
                // Правило: сабгруппа и FX посылают ТОЛЬКО в AUX.
                if (kind != kStrip && (b < kAuxBase || b >= kFxBase)) {
                    res.status = 400;
                    res.set_content(R"({"ok":false,"error":"only AUX destination"})", "application/json");
                    return;
                }
                const float oldLevel = sends[b].value.load();
                // Порог «посыл выключен»: UI шлёт −60 дБ как «−∞» (SEND_MIN),
                // движок хранит выключенное состояние как kSendOffDb.
                // kSilenceDb (−100) здесь слишком глубоко: −60 дБ — реальный уровень.
                constexpr float kSendOffUiDb = -59.5f;
                float newLevel = j.value("level_db", 0.0f);
                if (newLevel <= kSendOffUiDb) newLevel = kSendOffDb;
                sends[b].value.store(newLevel);
                sendPreArr[b].store(j.value("pre", wantPreDefault) ? 1 : 0);
                if (j.contains("send_pan"))
                    sendPan[b].value.store(std::clamp(j.value("send_pan", 0.0f), -1.0f, 1.0f));
                m.bumpRevision();
                const bool wasOn = oldLevel > kSilenceDb;
                const bool nowOn = newLevel > kSilenceDb;
                if (wasOn != nowOn) {
                    // Переход вкл/выкл — ветка посыла появляется/исчезает в плане →
                    // пересборка. Индекс в модели и в PlanBuild адресует kAuxBase+a,
                    // поэтому kSendOffDb здесь исключает «фантомный» посыл при remap.
                    session.requestRecompile();
                } else {
                    // Изменение уровня/панорамы существующего посыла — fast-path.
                    session.applyFastPath();
                }
            }
            else { res.status = 400; return; }

            res.set_content(R"({"ok":true})", "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // POST /api/slot/sidechain
    // {"ch":0,"kind":"strip","slot":0,
    //  "enabled":true,"source":1,"key_mode":1,"key_freq":200,"key_q":0.7,"gain_db":0}
    //
    // source — индекс источника В ДОМЕНЕ приёмника (канал для strip,
    // сабгруппа для bus). Домен вычисляется из kind: AUX/FX/мастер
    // сайдчейна не имеют.
    //
    // Изменение источника/домена — структурное (влияет на порядок
    // исполнения) → пересборка плана. key_mode/freq/q/gain — атомики,
    // применяются без пересборки.
    svr->Post("/api/slot/sidechain", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            EngineModel& m = session.model();
            const int ch   = j.value("ch", -1);
            const int idx  = j.value("slot", -1);
            const std::string kind = j.value("kind", "strip");
            if (ch < 0 || idx < 0) { res.status = 400; return; }

            // Домен: каналы слушают каналы, сабгруппы — сабгруппы.
            int domain = kScDomainNone, limit = 0;
            if (kind == "strip") {
                if (ch >= m.stripCount.load()) { res.status = 400; return; }
                domain = kScDomainStrip;
                limit  = m.stripCount.load();
            } else if (kind == "bus") {
                if (ch >= m.busCount.load()) { res.status = 400; return; }
                domain = kScDomainBus;
                limit  = m.busCount.load();
            } else {
                res.status = 400;
                res.set_content(R"({"ok":false,"error":"sidechain is only for strip/bus"})",
                                "application/json");
                return;
            }

            auto ref = session.slotRef(kind, ch);
            if (!ref.slots || idx >= ref.count->load()) { res.status = 400; return; }
            SlotModel& slot = (*ref.slots)[idx];

            // Сайдчейн осмыслен только для детекторных native-ядер.
            const char* t = slot.type.c_str();
            const bool scCapable = std::strcmp(t, "gate") == 0 ||
                                   std::strcmp(t, "comp") == 0 ||
                                   std::strcmp(t, "rcomp") == 0 ||
                                   std::strcmp(t, "eq8")  == 0;
            if (!scCapable) {
                res.status = 400;
                res.set_content(R"({"ok":false,"error":"slot kernel has no sidechain"})",
                                "application/json");
                return;
            }

            const bool enabled = j.value("enabled", false);
            const int  source  = j.value("source", -1);

            // Ключ: OFF — enabled=false; SELF — enabled=true, source<0 (свой
            // сигнал — по умолчанию); внешний — source >= 0 в домене приёмника.
            if (enabled) {
                if (source >= limit) {
                    res.status = 400;
                    res.set_content(R"({"ok":false,"error":"source out of domain"})",
                                    "application/json");
                    return;
                }
                if (source >= 0 && domain == kScDomainStrip && source == ch) {
                    res.status = 400;
                    res.set_content(R"({"ok":false,"error":"self sidechain"})",
                                    "application/json");
                    return;
                }
            }

            const int    oldSource = slot.scSource.load();
            const uint8_t oldDomain = slot.scDomain.load();
            const uint8_t oldEnabled = slot.scEnabled.load();
            slot.scEnabled.store(enabled ? 1 : 0, std::memory_order_relaxed);
            slot.scSource.store(enabled ? source : -1, std::memory_order_relaxed);
            slot.scDomain.store(static_cast<uint8_t>(enabled ? domain : kScDomainNone),
                                std::memory_order_relaxed);
            if (j.contains("key_mode"))
                slot.scKeyMode.store(static_cast<uint8_t>(std::clamp(j.value("key_mode", 0), 0, 3)),
                                     std::memory_order_relaxed);
            if (j.contains("key_freq"))
                slot.scKeyFreq.value.store(j.value("key_freq", 1000.0f), std::memory_order_relaxed);
            if (j.contains("key_q"))
                slot.scKeyQ.value.store(j.value("key_q", 0.7f), std::memory_order_relaxed);
            if (j.contains("gain_db"))
                slot.scGainDb.value.store(j.value("gain_db", 0.0f), std::memory_order_relaxed);

            // Структурное изменение — только при смене источника/включения.
            // Настройки фильтра ключа RT подхватывает из атомиков плана.
            const bool structural = (slot.scSource.load() != oldSource) ||
                                    (slot.scDomain.load() != oldDomain) ||
                                    (slot.scEnabled.load() != oldEnabled);
            if (structural) {
                m.bumpRevision();
                session.requestRecompile();
            } else if (const Plan* p = session.plan()) {
                // Быстрый путь: обновить атомики узла.
                const ChainNode* node = nullptr;
                int count = 0;
                if (kind == "strip" && ch < p->strips.size()) {
                    node = p->strips[ch].chain; count = p->strips[ch].chainCount;
                } else if (kind == "bus" && ch < p->buses.size()) {
                    node = p->buses[ch].chain; count = p->buses[ch].chainCount;
                }
                const int pos = session.chainIndexForSlot(kind, ch, idx);
                if (node && pos >= 0 && pos < count) {
                    ChainNode& nd = const_cast<ChainNode&>(node[pos]);
                    nd.scKeyMode.store(slot.scKeyMode.load(), std::memory_order_relaxed);
                    nd.scKeyFreq.store(slot.scKeyFreq.value.load(), std::memory_order_relaxed);
                    nd.scKeyQ.store(slot.scKeyQ.value.load(), std::memory_order_relaxed);
                    nd.scGain.store(slot.scGainDb.value.load(), std::memory_order_relaxed);
                }
            }

            res.set_content(R"({"ok":true})", "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // POST /api/aux/add {"name":"MON 1"} — новая AUX-шина (монитор).
    svr->Post("/api/aux/add", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body.empty() ? "{}" : req.body);
            EngineModel& m = session.model();
            const int idx = m.auxCount.load();
            if (idx >= kMaxAuxes) {
                res.status = 400;
                res.set_content(json{{ "ok", false },
                    { "error", "Лимит AUX: " + std::to_string(kMaxAuxes) }}.dump(),
                    "application/json");
                return;
            }
            auto& a = m.auxes[static_cast<size_t>(idx)];
            a.name = j.value("name", "AUX " + std::to_string(idx + 1));
            a.active.store(1);
            a.postMaster.store(0);
            a.matrixSrc.store(0);
            a.faderDb.value.store(0.0f);
            m.auxCount.store(idx + 1);
            m.bumpRevision();
            session.requestRecompile();
            json r = { { "ok", true }, { "index", idx }, { "send_base", kAuxBase + idx } };
            res.set_content(r.dump(), "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // POST /api/fx/add {"name":"REVERB"} — новый FX-канал (возврат в мастер).
    svr->Post("/api/fx/add", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body.empty() ? "{}" : req.body);
            EngineModel& m = session.model();
            const int idx = m.fxCount.load();
            if (idx >= kMaxFx) {
                res.status = 400;
                res.set_content(json{{ "ok", false },
                    { "error", "Лимит FX: " + std::to_string(kMaxFx) }}.dump(),
                    "application/json");
                return;
            }
            auto& f = m.fx[static_cast<size_t>(idx)];
            f.name = j.value("name", "FX " + std::to_string(idx + 1));
            f.active.store(1);
            f.toMaster.store(1);
            f.faderDb.value.store(0.0f);
            f.dryDb.value.store(kSendOffDb);
            m.fxCount.store(idx + 1);
            m.bumpRevision();
            session.requestRecompile();
            json r = { { "ok", true }, { "index", idx }, { "send_base", kFxBase + idx } };
            res.set_content(r.dump(), "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // POST /api/output/patch {"out":0,"master":true|false,"bus":N|null,"aux":N|null}
    // Назначение источников на физический выход (мониторы, дополнительная пара).
    svr->Post("/api/output/patch", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            EngineModel& m = session.model();
            const int o = j.value("out", -1);
            if (o < 0 || o >= m.outCount.load()) { res.status = 400; return; }
            OutputModel& out = m.outs[static_cast<size_t>(o)];
            if (j.contains("master")) {
                const bool on = j.value("master", true);
                out.enabled[outSrcMasterL(0)].store(on ? 1 : 0);
                out.enabled[outSrcMasterR(0)].store(on ? 1 : 0);
            }
            if (j.contains("bus")) {
                for (int b = 0; b < kMaxBuses; ++b) {
                    out.enabled[outSrcBusL(b)].store(0);
                    out.enabled[outSrcBusR(b)].store(0);
                }
                const int b = j.value("bus", -1);
                if (b >= 0 && b < m.busCount.load()) out.enabled[outSrcBusL(b)].store(1);
            }
            if (j.contains("aux")) {
                for (int a = 0; a < kMaxAuxes; ++a) {
                    out.enabled[outSrcAuxL(a)].store(0);
                    out.enabled[outSrcAuxR(a)].store(0);
                }
                const int a = j.value("aux", -1);
                if (a >= 0 && a < m.auxCount.load()) out.enabled[outSrcAuxL(a)].store(1);
            }
            out.active.store(1);
            m.bumpRevision();
            session.requestRecompile();
            res.set_content(R"({"ok":true})", "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // POST /api/output/set {"out":0,"source":2,"enabled":true}
    // Бинарный кросс-поинт матрицы (для вкладки ROUTING/OUT).
    // source: 0=MasterL, 1=MasterR, 2..2+kMaxBuses-1 = шина, далее AUX.
    svr->Post("/api/output/set", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            EngineModel& m = session.model();
            const int o = j.value("out", -1);
            const int src = j.value("source", -1);
            if (o < 0 || o >= m.outCount.load() || src < 0 || src >= kMaxOutSrc) {
                res.status = 400; return;
            }
            OutputModel& out = m.outs[static_cast<size_t>(o)];
            out.enabled[src].store(j.value("enabled", false) ? 1 : 0);
            out.active.store(1);
            m.bumpRevision();
            session.requestRecompile();
            res.set_content(R"({"ok":true})", "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // POST /api/output/delay {"out":N,"delay_ms":X} — фиксированная задержка
    // выхода (0..kMaxOutputDelayMs). Structural: меняет delaySamples/PDC —
    // plan recompile.
    svr->Post("/api/output/delay", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            EngineModel& m = session.model();
            const int o = j.value("out", -1);
            if (o < 0 || o >= m.outCount.load()) { res.status = 400; return; }
            float ms = j.value("delay_ms", 0.0f);
            if (ms < 0.f) ms = 0.f;
            if (ms > kMaxOutputDelayMs) ms = kMaxOutputDelayMs;
            m.outs[static_cast<size_t>(o)].delayMs.value.store(ms, std::memory_order_relaxed);
            session.requestRecompile();
            res.set_content(json{ {"ok", true}, {"delay_ms", ms} }.dump(), "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // GET /api/routing — снимок для вкладки ROUTING: входы/выходы, каналы
    // (вход+группа), шины, AUX/FX, кросс-поинты выходов.
    svr->Get("/api/routing", [&session](const httplib::Request& req, httplib::Response& res) {
        (void)req;
        EngineModel& m = session.model();
        const auto st = session.status();
        json channels = json::array();
        for (int i = 0; i < m.stripCount.load(); ++i) {
            const auto& s = m.strips[static_cast<size_t>(i)];
            if (!s.active.load()) continue;
            channels.push_back({ { "id", i }, { "name", s.name },
                                 { "input", s.physInput.load(std::memory_order_relaxed) },
                                 { "input_r", s.physInputR.load(std::memory_order_relaxed) },
                                 { "stereo", !!s.stereo.load(std::memory_order_relaxed) },
                                 { "group", s.groupAssign.load(std::memory_order_relaxed) } });
        }
        json buses = json::array();
        for (int b = 0; b < m.busCount.load(); ++b) {
            // Шипы всегда стерео: источники в выходной матрице — два слота
            // (L/R) для парного патча (OUT n ← L, OUT n+1 ← R).
            buses.push_back({ { "id", b }, { "name", m.buses[static_cast<size_t>(b)].name },
                              { "stereo", true },
                              { "src_l", outSrcBusL(b) },
                              { "src_r", outSrcBusR(b) } });
        }
        json auxes = json::array();
        for (int a = 0; a < m.auxCount.load(); ++a)
            auxes.push_back({ { "id", a }, { "name", m.auxes[static_cast<size_t>(a)].name },
                              { "stereo", !!m.auxes[static_cast<size_t>(a)].stereo.load() },
                              { "post_master", !!m.auxes[static_cast<size_t>(a)].postMaster.load() },
                              { "matrix_src", static_cast<int>(m.auxes[static_cast<size_t>(a)].matrixSrc.load()) },
                              { "src_l", outSrcAuxL(a) },
                              { "src_r", outSrcAuxR(a) } });
        json fx = json::array();
        for (int f = 0; f < m.fxCount.load(); ++f) {
            fx.push_back({ { "id", f }, { "name", m.fx[static_cast<size_t>(f)].name } });
        }
        json outs = json::array();
        for (int o = 0; o < m.outCount.load(); ++o) {
            const auto& out = m.outs[static_cast<size_t>(o)];
            json en = json::array();
            for (int s = 0; s < kMaxOutSrc; ++s)
                en.push_back(out.enabled[s].load(std::memory_order_relaxed) ? 1 : 0);
            outs.push_back({ { "id", o }, { "phys", out.physOutput.load(std::memory_order_relaxed) },
                             { "enabled", en },
                             { "delay_ms", out.delayMs.value.load(std::memory_order_relaxed) } });
        }
        const int plCh = session.player().channels();
        const int plRate = session.player().rate();
        json j = { { "numInputs", st.inCh }, { "numOutputs", st.outCh },
                   { "playerChannels", plCh }, { "playerBase", kPlayerInBase }, { "playerRate", plRate },
                   { "channels", channels }, { "buses", buses },
                   { "auxes", auxes }, { "fx", fx }, { "outs", outs },
                   { "numBusSrc", kMaxBuses }, { "numAuxSrc", kMaxAuxes } };
        res.set_header("Cache-Control", "no-store");
        res.set_content(j.dump(), "application/json");
    });

    // Отдаёт только метры и клипы — лёгкий ответ без всего состояния.
    svr->Get("/api/meters", [&session](const httplib::Request&, httplib::Response& res) {
        const Plan* p = session.plan();
        json strips = json::array();
        json buses  = json::array();
        json auxes  = json::array();
        json fx     = json::array();
        if (p) {
            for (int i = 0; i < p->strips.size(); ++i) {
                const auto& s = p->strips[i];
                strips.push_back({
                    { "id", i },
                    { "db", s.meterPeakDb.load(std::memory_order_relaxed) },
                    { "dbL", s.meterPeakL.load(std::memory_order_relaxed) },
                    { "dbR", s.meterPeakR.load(std::memory_order_relaxed) },
                    { "peak", s.meterPeak.load(std::memory_order_relaxed) },
                    { "clip", s.clip.load(std::memory_order_relaxed) != 0 }
                });
            }
            for (int i = 0; i < p->buses.size(); ++i) {
                const auto& b = p->buses[i];
                buses.push_back({
                    { "id", i },
                    { "db", b.meterPeakDb.load(std::memory_order_relaxed) },
                    { "dbL", b.meterPeakL.load(std::memory_order_relaxed) },
                    { "dbR", b.meterPeakR.load(std::memory_order_relaxed) },
                    { "peak", b.meterPeak.load(std::memory_order_relaxed) },
                    { "clip", b.clip.load(std::memory_order_relaxed) != 0 }
                });
            }
            // AUX и FX — отдельные полосы в MIX; без них их метры мертвы.
            for (int i = 0; i < p->auxes.size(); ++i) {
                const auto& a = p->auxes[i];
                auxes.push_back({
                    { "id", i },
                    { "db", a.meterPeakDb.load(std::memory_order_relaxed) },
                    { "dbL", a.meterPeakL.load(std::memory_order_relaxed) },
                    { "dbR", a.meterPeakR.load(std::memory_order_relaxed) },
                    { "peak", a.meterPeak.load(std::memory_order_relaxed) },
                    { "clip", a.clip.load(std::memory_order_relaxed) != 0 }
                });
            }
            for (int i = 0; i < p->fx.size(); ++i) {
                const auto& f = p->fx[i];
                fx.push_back({
                    { "id", i },
                    { "db", f.meterPeakDb.load(std::memory_order_relaxed) },
                    { "dbL", f.meterPeakL.load(std::memory_order_relaxed) },
                    { "dbR", f.meterPeakR.load(std::memory_order_relaxed) },
                    { "peak", f.meterPeak.load(std::memory_order_relaxed) },
                    { "clip", f.clip.load(std::memory_order_relaxed) != 0 }
                });
            }
        }
        json master = { { "db", p ? session.masterMeterDb() : -60.0f } };
        if (p) {
            master["dbL"] = p->master.masterPeakL.load(std::memory_order_relaxed);
            master["dbR"] = p->master.masterPeakR.load(std::memory_order_relaxed);
            master["clip"] = p->master.masterClip.load(std::memory_order_relaxed) != 0;
        }
        json j = { { "strips", strips }, { "buses", buses },
                   { "auxes", auxes }, { "fx", fx }, { "master", master } };
        res.set_header("Cache-Control", "no-store");
        res.set_content(j.dump(), "application/json");
    });

    // POST /api/clip/clear — погасить лампочки клипа (все).
    svr->Post("/api/clip/clear", [&session](const httplib::Request&, httplib::Response& res) {
        session.clearClips();
        res.set_content(R"({"ok":true})", "application/json");
    });
}

} // namespace mixg::api
