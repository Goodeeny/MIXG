#include "net/Api.h"

#include "transport/TransportConfig.h"
#include "clap/PluginBridge.h"
#include "clap/Scanner.h"
#include "control/EntityOps.h"
#include "control/SessionStore.h"
#include "plan/KernelRegistry.h"
#include "plan/PlanMatrix.h"

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <cstdlib>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

using json = nlohmann::json;

namespace mixg {
namespace {

// SlotModel содержит std::atomic и не копируется. Для перестановки слотов
// нужен снимок: тип, id плагина, bypass, значения параметров.
struct SlotSnapshot {
    std::string type;
    std::string pluginId;
    std::string irPath;
    std::string namPath;
    uint8_t     bypass = 0;
    uint8_t     valueCount = 0;
    float       values[kMaxKernelParams]{};
};

SlotSnapshot snapshotSlot(const SlotModel& src) {
    SlotSnapshot s;
    s.type = src.type;
    s.pluginId = src.pluginId;
    s.irPath = src.irPath;
    s.namPath = src.namPath;
    s.bypass = src.bypass.load(std::memory_order_relaxed);
    s.valueCount = src.valueCount.load(std::memory_order_relaxed);
    for (int i = 0; i < s.valueCount; ++i)
        s.values[i] = src.values[i].value.load(std::memory_order_relaxed);
    return s;
}

void restoreSlot(SlotModel& dst, const SlotSnapshot& s) {
    dst.type = s.type;
    dst.pluginId = s.pluginId;
    dst.irPath = s.irPath;
    dst.namPath = s.namPath;
    dst.bypass.store(s.bypass, std::memory_order_relaxed);
    for (int i = 0; i < s.valueCount; ++i)
        dst.values[i].value.store(s.values[i], std::memory_order_relaxed);
    dst.valueCount.store(s.valueCount, std::memory_order_relaxed);
}

void copySlot(SlotModel& dst, const SlotModel& src) {
    if (&dst == &src) return;
    restoreSlot(dst, snapshotSlot(src));
}

} // namespace

Api::Api(Session& s) : session_(s) {}

bool Api::start(const std::string& bindAddr, int port, std::string& err) {
    auto* svr = new httplib::Server();
    server_ = svr;

    // GET /api/status — здоровье движка.
    svr->Get("/api/status", [this](const httplib::Request&, httplib::Response& res) {
        auto st = session_.status();
        json j = {
            { "running", st.running },
            { "device_in", st.deviceIn },
            { "device_out", st.deviceOut },
            { "period", st.period },
            { "rate", st.rate },
            { "in_ch", st.inCh },
            { "out_ch", st.outCh },
            { "xruns", st.xruns },
            { "reconnects", st.reconnects },
            { "device_lost", st.deviceLost },
            { "input_peaks", session_.inputPeaks() },
            { "avg_proc_us", st.avgProcUs },
            { "max_proc_us", st.maxProcUs },
            // wake→write: сколько целиком занял блок от пробуждения
            // до записи. Если оно > period/rate — будет xrun, даже если DSP
            // сам по себе быстрый.
            { "avg_wake_us", st.avgWakeUs },
            { "max_wake_us", st.maxWakeUs },
            { "late_2x", st.late2x },
            { "late_20x", st.late20x },
            { "max_gap_us", st.maxGapUs },
            { "dsp_load_pct", st.dspLoadPct },
            { "plan_revision", st.planRevision }
        };
        res.set_content(j.dump(), "application/json");
    });

    // GET /api/devices — список устройств.
    //
    // На транспортном уровне PipeWire устройствами владеет граф, а не мы:
    // список отдаёт `pw-cli`/`pactl`, а API оставлен для совместимости UI.
    svr->Get("/api/devices", [](const httplib::Request&, httplib::Response& res) {
        json j = { { "devices", json::array() },
                   { "note", "devices are managed by PipeWire; use pw-cli / helvum" } };
        res.set_content(j.dump(), "application/json");
    });

    // POST /api/engine/start — открыть и запустить по параметрам.
    svr->Post("/api/engine/start", [this](const httplib::Request& req, httplib::Response& res) {
        TransportConfig cfg;
        try {
            auto j = json::parse(req.body);
            if (j.contains("transport"))  cfg.transport  = j["transport"];
            if (j.contains("in_device"))  cfg.pcmIn      = j["in_device"];
            if (j.contains("out_device")) cfg.pcmOut     = j["out_device"];
            if (j.contains("node_name"))  cfg.nodeName   = j["node_name"];
            if (j.contains("rate"))       cfg.rate       = j["rate"];
            if (j.contains("period"))     cfg.period     = j["period"];
            if (j.contains("in_ch"))      cfg.inCh       = j["in_ch"];
            if (j.contains("out_ch"))     cfg.outCh      = j["out_ch"];
        } catch (const std::exception&) {
            res.status = 400;
            res.set_content(R"({"ok":false,"error":"invalid json"})", "application/json");
            return;
        }
        std::string err;
        if (!session_.openDevice(cfg, err)) {
            res.status = 400;
            json j = { { "ok", false }, { "error", err } };
            res.set_content(j.dump(), "application/json");
            return;
        }
        session_.startEngine();
        res.set_content(R"({"ok":true})", "application/json");
    });

    // GET /api/spectrum?scope=master|eq&kind=strip&ch=0&slot=0
    // scope=master — мастер-выход; scope=eq — сигнал ПОСЛЕ слота эквалайзера.
    // Для scope=eq вызывающий передаёт kind/ch/slot тем же запросом —
    // анализатор переключается на этот источник.
    svr->Get("/api/spectrum", [this](const httplib::Request& req, httplib::Response& res) {
        const SpectrumAnalyzer& sa = session_.spectrum();
        if (!sa.ready()) {
            res.set_content(R"({"ok":false,"error":"analyzer not available"})",
                            "application/json");
            return;
        }

        // Обеспечиваем нужный тап. Это дешёвая операция (без пересборки).
        const std::string scope = req.has_param("scope") ? req.get_param_value("scope") : "master";
        bool useTap = false;
        if (scope == "eq") {
            const std::string kind = req.has_param("kind") ? req.get_param_value("kind") : "strip";
            const int ch   = req.has_param("ch")   ? std::stoi(req.get_param_value("ch"))   : -1;
            const int slot = req.has_param("slot") ? std::stoi(req.get_param_value("slot")) : -1;
            useTap = session_.setSpectrumTap(kind, ch, slot);
        }

        float bins[kSpectrumBins];
        const SpectrumTap& src = useTap ? sa.tap() : sa.master();
        const int n = src.read(bins, kSpectrumBins);
        json amps = json::array();
        for (int i = 0; i < n; ++i) amps.push_back(bins[i]);
        json r = {
            { "ok", true },
            { "scope", useTap ? "eq" : "master" },
            { "low_hz",  sa.freqLow() },
            { "high_hz", sa.freqHigh() },
            { "bins",    n },
            { "db",      std::move(amps) }
        };
        res.set_header("Cache-Control", "no-store");
        res.set_content(r.dump(), "application/json");
    });

    // POST /api/spectrum/tap {"kind":"strip","ch":2,"slot":0}
    // Явное управление тапом (UI открыл/закрыл эквалайзер).
    // ch = -1 — выключить.
    svr->Post("/api/spectrum/tap", [this](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body.empty() ? "{}" : req.body);
            const std::string kind = j.value("kind", "strip");
            const int ch   = j.value("ch", -1);
            const int slot = j.value("slot", -1);
            if (ch < 0 || slot < 0) { session_.clearSpectrumTap(); }
            else if (!session_.setSpectrumTap(kind, ch, slot)) {
                res.status = 400;
                res.set_content(R"({"ok":false,"error":"tap target not found"})",
                                "application/json");
                return;
            }
            res.set_content(R"({"ok":true})", "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // POST /api/engine/stop
    svr->Post("/api/engine/stop", [this](const httplib::Request&, httplib::Response& res) {
        session_.stopEngine();
        res.set_content(R"({"ok":true})", "application/json");
    });

    // GET /api/state — модель сессии (для UI).
    svr->Get("/api/state", [this](const httplib::Request&, httplib::Response& res) {
        EngineModel& m = session_.model();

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
            buses.push_back({
                { "id", b }, { "name", x.name },
                { "active", !!x.active.load() },
                { "mute", !!x.mute.load() },
                { "solo", !!x.solo.load() },
                { "fader_db", x.faderDb.value.load() },
                { "pan", x.pan.value.load() },
                { "mute_group", x.muteGroup.load() },
                { "out_target", x.outTarget.load() },   // 0 = мастер, b+1 = шина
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
                              { "to_master", !!x.toMaster.load() },
                              { "fader_db", x.faderDb.value.load() },
                              { "pan", x.pan.value.load() },
                              { "stereo", !!x.stereo.load() },
                              { "slots", slotsOf(x.slots, x.slotCount.load()) } });
        }
        json fx = json::array();
        for (int f = 0; f < m.fxCount.load(); ++f) {
            auto& x = m.fx[f];
            fx.push_back({ { "id", f }, { "name", x.name },
                           { "active", !!x.active.load() },
                           { "mute", !!x.mute.load() },
                           { "solo", !!x.solo.load() },
                           { "to_master", !!x.toMaster.load() },
                           { "fader_db", x.faderDb.value.load() },
                           { "pan", x.pan.value.load() },
                           { "dry_db", x.dryDb.value.load() },
                           { "slots", slotsOf(x.slots, x.slotCount.load()) } });
        }

        const Plan* p = session_.plan();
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
            { "revision", m.revision.load() },
            { "latency_samples", p ? p->latencySamples : 0 },
            { "solo_count", p ? p->master.soloCount.load() : 0 },
            { "solo_mute_db", m.master.soloAttnDb.load() }
        };
        res.set_content(j.dump(), "application/json");
    });

    // POST /api/param — быстрые параметры (atomic, без пересборки плана).
    // Форма: {"target":"strip"|"bus"|"master", "ch":N, "param":"faderDb", "value":-6}
    svr->Post("/api/param", [this](const httplib::Request& req, httplib::Response& res) {
        json j;
        try { j = json::parse(req.body); }
        catch (const std::exception&) { res.status = 400; return; }

        const std::string target = j.value("target", "strip");
        const std::string p      = j.value("param", "");
        const float       v      = j.value("value", 0.0f);
        const int         ch     = j.value("ch", 0);

        bool ok = false;
        if (target == "strip")       ok = session_.trySetStripParam(ch, p, v);
        else if (target == "bus")    ok = session_.trySetBusParam(ch, p, v);
        else if (target == "aux")    ok = session_.trySetAuxParam(ch, p, v);
        else if (target == "fx")     ok = session_.trySetFxParam(ch, p, v);
        else if (target == "master") ok = session_.trySetMasterParam(p, v);

        if (!ok) {
            res.status = 400;
            res.set_content(R"({"ok":false,"error":"unknown target/param"})", "application/json");
            return;
        }
        res.set_content(R"({"ok":true})", "application/json");
    });

    // POST /api/strip/add  {"name":"Kick","input":2}
    svr->Post("/api/strip/add", [this](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            EngineModel& m = session_.model();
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
            s.physInput.store(j.value("input", idx));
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
            session_.requestRecompile();
            json r = { { "ok", true }, { "index", idx } };
            res.set_content(r.dump(), "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // POST /api/strip/remove {"ch":0}
    svr->Post("/api/strip/remove", [this](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            EngineModel& m = session_.model();
            const int ch = j.value("ch", -1);
            if (ch < 0 || ch >= kMaxStrips) { res.status = 400; return; }
            m.strips[ch].active.store(0);
            m.strips[ch].physInput.store(-1);
            m.bumpRevision();
            session_.requestRecompile();
            res.set_content(R"({"ok":true})", "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // POST /api/slot/add {"ch":0,"type":"eq8","kind":"strip|bus|aux|fx"}
    // kind по умолчанию strip — старые клиенты продолжают работать.
    svr->Post("/api/slot/add", [this](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            EngineModel& m = session_.model();
            const int ch = j.value("ch", -1);
            const std::string kind = j.value("kind", "strip");
            const std::string type = j.value("type", "");
            if (ch < 0 || type.empty()) { res.status = 400; return; }
            if (!hasKernel(type.c_str())) {
                json e = { { "ok", false }, { "error", "unknown kernel type" } };
                res.status = 400;
                res.set_content(e.dump(), "application/json");
                return;
            }

            // Все сущности имеют одинаковый набор слотов — выбираем по kind.
            auto ref = session_.slotRef(kind, ch);
            if (!ref.slots) { res.status = 400; return; }

            const int n = ref.count->load();
            if (n >= kMaxSlots) { res.status = 400; res.set_content(R"({"error":"max slots"})", "application/json"); return; }
            SlotModel& slot = (*ref.slots)[n];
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
            ref.count->store(n + 1);
            m.bumpRevision();
            session_.requestRecompile();
            res.set_content(R"({"ok":true})", "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // POST /api/slot/bypass {"ch":0,"kind":"strip","slot":1,"bypass":true}
    svr->Post("/api/slot/bypass", [this](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            const int ch   = j.value("ch", -1);
            const int slot = j.value("slot", -1);
            const std::string kind = j.value("kind", "strip");
            const bool on = j.value("bypass", true);

            auto ref = session_.slotRef(kind, ch);
            if (!ref.slots || slot < 0 || slot >= ref.count->load()) { res.status = 400; return; }
            (*ref.slots)[slot].bypass.store(on ? 1 : 0, std::memory_order_relaxed);

            // Bypass — параметр узла, топология не меняется: без пересборки.
            // Пишем напрямую в ChainNode — это атомик, RT читает его на блоке.
            if (Plan* p = session_.planForWrite()) {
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
                if (start && slot < count)
                    start[slot].bypass.store(on, std::memory_order_relaxed);
            }
            res.set_content(R"({"ok":true})", "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // POST /api/slot/param {"ch":0,"kind":"strip","slot":0,"param":3,"value":6}
    // Значение — в user-единицах. Изменение структуры не делает: но если ядро
    // добавило/сняло задержку, нужна пересборка (PDC).
    svr->Post("/api/slot/param", [this](const httplib::Request& req, httplib::Response& res) {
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

            auto ref = session_.slotRef(kind, ch);
            if (!ref.slots || idx >= ref.count->load()) { res.status = 400; return; }

            SlotModel& slot = (*ref.slots)[idx];

            // Нативное ядро: параметр по индексу, клампим по ParamDesc.
            // CLAP: параметр по clap_id через живой экземпляр плагина.
            const KernelDesc* kd = findNativeKernel(slot.type.c_str());
            if (!kd) {
                if (!isClapSlotType(slot.type.c_str())) { res.status = 400; return; }
                clap::Instance* inst = nullptr;
                if (Plan* p = session_.planForWrite()) {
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
            const float clamped = std::clamp(value, pd.min, pd.max);

            // Модель — источник истины для пересборок и сохранения сессии.
            slot.values[par].value.store(clamped, std::memory_order_relaxed);
            slot.values[par].stamp.fetch_add(1, std::memory_order_relaxed);

            // НЕ пересобираем план: параметры ядра применяются на месте через
            // fast-path (applyModelParams → desc->set). Полная пересборка на
            // каждый шаг ручки создавала новый фильтр с нулевым состоянием —
            // это и давало скрип при движении GAIN.
            // Исключение — ядра, у которых параметр меняет latency (PDC).
            // Сейчас таким является только CLAP (свои задержки плагина);
            // для нативных латентность постоянна при любых параметрах.
            session_.applyFastPath();

            json r = { { "ok", true }, { "value", clamped } };
            res.set_content(r.dump(), "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // POST /api/slot/loadfile {kind,ch,slot,file:"ir"|"nam",path}
    // Загружает IR/NAM в нативное ядро (AmpForge). Путь сохраняется в модели
    // и перезагружается при пересборке плана; пустой path — очистить.
    svr->Post("/api/slot/loadfile", [this](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            const int ch   = j.value("ch", -1);
            const int slot = j.value("slot", -1);
            const std::string kind = j.value("kind", "strip");
            const std::string file = j.value("file", "");
            const std::string path = j.value("path", "");
            if (ch < 0 || slot < 0 || (file != "ir" && file != "nam")) { res.status = 400; return; }
            auto ref = session_.slotRef(kind, ch);
            if (!ref.slots || slot >= ref.count->load()) { res.status = 400; return; }
            SlotModel& sm = (*ref.slots)[slot];
            const KernelDesc* kd = findNativeKernel(sm.type.c_str());
            if (!kd || !kd->loadFile) {
                res.status = 400;
                res.set_content(R"({"ok":false,"error":"not a file-loading native kernel"})", "application/json");
                return;
            }
            const int fkind = (file == "ir") ? 0 : 1;
            // Сразу — в живой узел (без ожидания пересборки).
            bool applied = true;
            if (!path.empty()) {
                applied = false;
                if (Plan* p = session_.planForWrite()) {
                    ChainNode* node = nullptr; int count = 0;
                    if (kind == "strip" && ch < (int)p->strips.size()) { node = p->strips[ch].chain; count = p->strips[ch].chainCount; }
                    else if (kind == "bus" && ch < (int)p->buses.size()) { node = p->buses[ch].chain; count = p->buses[ch].chainCount; }
                    else if (kind == "aux" && ch < (int)p->auxes.size()) { node = p->auxes[ch].chain; count = p->auxes[ch].chainCount; }
                    else if (kind == "fx" && ch < (int)p->fx.size()) { node = p->fx[ch].chain; count = p->fx[ch].chainCount; }
                    else if (kind == "master") { node = p->master.chain; count = p->master.chainCount; }
                    if (node && slot < count && node[slot].desc && node[slot].desc->loadFile)
                        applied = node[slot].desc->loadFile(node[slot].state, fkind, path.c_str());
                }
                if (!applied) {
                    res.set_content("{\"ok\":false,\"error\":\"load failed (bad file?)\"}", "application/json");
                    return;
                }
            }
            // Персистентность: путь в модели (для пересборки и сессии).
            if (file == "ir") sm.irPath = path; else sm.namPath = path;
            json r = { { "ok", true }, { "applied", applied } };
            res.set_content(r.dump(), "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // POST /api/slot/move {"ch":0,"kind":"strip","from":0,"to":2}
    // Перестановка слота: порядок обработки меняется, поэтому пересборка.
    svr->Post("/api/slot/move", [this](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            EngineModel& m = session_.model();
            const int ch   = j.value("ch", -1);
            const int from = j.value("from", -1);
            const int to   = j.value("to", -1);
            const std::string kind = j.value("kind", "strip");

            auto ref = session_.slotRef(kind, ch);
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
            session_.requestRecompile();
            res.set_content(R"({"ok":true})", "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // POST /api/slot/remove {"ch":0,"kind":"strip","slot":1}
    svr->Post("/api/slot/remove", [this](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            EngineModel& m = session_.model();
            const int ch   = j.value("ch", -1);
            const int slot = j.value("slot", -1);
            const std::string kind = j.value("kind", "strip");

            auto ref = session_.slotRef(kind, ch);
            if (!ref.slots) { res.status = 400; return; }
            const int n = ref.count->load();
            if (slot < 0 || slot >= n) { res.status = 400; return; }

            // Сдвиг на месте: параметры едут вместе со слотом, иначе ручки
            // «перепрыгивают» на чужие значения после удаления.
            auto& slots = *ref.slots;
            for (int i = slot; i < n - 1; ++i) {
                slots[i].type      = slots[i + 1].type;
                slots[i].pluginId  = slots[i + 1].pluginId;
                slots[i].bypass.store(slots[i + 1].bypass.load());
                // Сайдчейн едет вместе со слотом.
                slots[i].scEnabled.store(slots[i + 1].scEnabled.load());
                slots[i].scSource.store(slots[i + 1].scSource.load());
                slots[i].scDomain.store(slots[i + 1].scDomain.load());
                slots[i].scKeyMode.store(slots[i + 1].scKeyMode.load());
                slots[i].scKeyFreq.value.store(slots[i + 1].scKeyFreq.value.load());
                slots[i].scKeyQ.value.store(slots[i + 1].scKeyQ.value.load());
                slots[i].scGainDb.value.store(slots[i + 1].scGainDb.value.load());
                const int nv = slots[i + 1].valueCount.load();
                for (int q = 0; q < nv; ++q)
                    slots[i].values[q].value.store(
                        slots[i + 1].values[q].value.load(std::memory_order_relaxed));
                slots[i].valueCount.store(static_cast<uint8_t>(nv));
            }
            SlotModel& last = slots[n - 1];
            last.type.clear();
            last.pluginId.clear();
            last.resetSidechain();
            last.valueCount.store(0);
            ref.count->store(n - 1);
            m.bumpRevision();
            session_.requestRecompile();
            res.set_content(R"({"ok":true})", "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // POST /api/entity/update {"kind":"strip","ch":0,"name":"Kick","color":"--a2",
    //                          "input":2,"group":0,"main":true}
    // Метаданные сущности: имя/цвет хранятся только в модели и не трогают DSP,
    // вход/группа меняют маршрутизацию → пересборка.
    svr->Post("/api/entity/update", [this](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            EngineModel& m = session_.model();
            const std::string kind = j.value("kind", "strip");
            const int ch = j.value("ch", -1);
            bool structural = false;

            if (kind == "strip") {
                if (ch < 0 || ch >= m.stripCount.load()) { res.status = 400; return; }
                StripModel& s = m.strips[static_cast<size_t>(ch)];
                if (j.contains("name"))  s.name = j.value("name", s.name);
                if (j.contains("input")) {
                    const int inp = j.value("input", -1);
                    if (inp < -1 || inp >= kMaxDevIn) { res.status = 400; return; }
                    s.physInput.store(inp, std::memory_order_relaxed);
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
                if (j.contains("mute_group"))
                    s.muteGroup.store(j.value("mute_group", -1), std::memory_order_relaxed);
                if (j.contains("phase")) {
                    const bool ph = j.value("phase", false);
                    s.phase.store(ph ? 1 : 0, std::memory_order_relaxed);
                    // Фаза — fast-path параметр: применяем без пересборки.
                    if (Plan* p = session_.planForWrite(); p && ch < p->strips.size())
                        p->strips[ch].phase.store(ph ? 1 : 0, std::memory_order_relaxed);
                }
                if (j.contains("stereo")) {
                    // Смена моно/стерео меняет источник (2 входа) и физический
                    // layout буферов → структурная пересборка плана.
                    s.stereo.store(j.value("stereo", false) ? 1 : 0, std::memory_order_relaxed);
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

                if (kind == "aux" && j.contains("to_master"))
                    m.auxes[static_cast<size_t>(ch)].toMaster.store(
                        j.value("to_master", false) ? 1 : 0, std::memory_order_relaxed);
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
                if (kind == "bus" && j.contains("mute_group"))
                    m.buses[static_cast<size_t>(ch)].muteGroup.store(
                        j.value("mute_group", -1), std::memory_order_relaxed);
            } else { res.status = 400; return; }

            m.bumpRevision();
            if (structural) session_.requestRecompile();
            else session_.recountMuteGroups();
            res.set_content(R"({"ok":true})", "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // POST /api/entity/remove {"kind":"aux"} — удалить ПОСЛЕДНЮЮ сущность вида.
    // Только последнюю: ссылки на индексы (посылы, группы) не сдвигаются.
    svr->Post("/api/entity/remove", [this](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            const std::string kind = j.value("kind", "");
            std::string err;
            if (!removeLastEntity(session_, kind, err)) {
                res.status = 400;
                json e = { { "ok", false }, { "error", err } };
                res.set_content(e.dump(), "application/json");
                return;
            }
            res.set_content(R"({"ok":true})", "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // POST /api/bus/add {"name":"Drums"} — новая шина.
    svr->Post("/api/bus/add", [this](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            EngineModel& m = session_.model();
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
            session_.requestRecompile();
            json r = { { "ok", true }, { "index", idx } };
            res.set_content(r.dump(), "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // POST /api/route {"strip":0,"group":1} — main стрипа в группу (-1 = мастер).
    // POST /api/route {"strip":0,"send":2,"level_db":-6,"pre":false} — посыл.
    // POST /api/route {"strip":0,"aux":0,"level_db":-6,"pre":true} — посыл в AUX.
    // POST /api/route {"strip":0,"fx":1,"level_db":-6,"pre":false} — посыл в FX.
    svr->Post("/api/route", [this](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            EngineModel& m = session_.model();
            const int ch = j.value("strip", -1);
            if (ch < 0 || ch >= m.stripCount.load()) { res.status = 400; return; }
            auto& s = m.strips[static_cast<size_t>(ch)];

            if (j.contains("group")) {
                const int g = j.value("group", -1);
                if (g >= m.busCount.load()) { res.status = 400; return; }
                s.groupAssign.store(g);
                m.bumpRevision();
                session_.requestRecompile();   // меняет топологию → пересборка
            }
            else if (j.contains("send")) {
                const int b = j.value("send", -1);
                if (b < 0 || b >= m.busCount.load()) { res.status = 400; return; }
                s.sends[b].value.store(j.value("level_db", 0.0f));
                s.sendPre[b].store(j.value("pre", false) ? 1 : 0);
                // Панорама посыла: влияет на стерео-AUX. В моно-AUX игнорируется.
                if (j.contains("send_pan"))
                    s.sendPan[b].value.store(std::clamp(j.value("send_pan", 0.0f), -1.0f, 1.0f));
                m.bumpRevision();
                session_.requestRecompile();   // посыл добавляет ветку → пересборка
            }
            else if (j.contains("aux") || j.contains("fx")) {
                // Плоский индекс назначения — единое пространство Types.h.
                const bool isAux = j.contains("aux");
                const int idx = j.value(isAux ? "aux" : "fx", -1);
                const int limit = isAux ? m.auxCount.load() : m.fxCount.load();
                if (idx < 0 || idx >= limit) { res.status = 400; return; }
                const int b = isAux ? (kAuxBase + idx) : (kFxBase + idx);
                s.sends[b].value.store(j.value("level_db", 0.0f));
                s.sendPre[b].store(j.value("pre", isAux) ? 1 : 0);
                if (j.contains("send_pan"))
                    s.sendPan[b].value.store(std::clamp(j.value("send_pan", 0.0f), -1.0f, 1.0f));
                m.bumpRevision();
                session_.requestRecompile();
            }
            else if (j.contains("bus_out")) {
                // назначение шины: {"bus":0,"bus_out":-1|-2|...} (-1 = мастер, b = шина b)
                const int b = j.value("bus", -1);
                if (b < 0 || b >= m.busCount.load()) { res.status = 400; return; }
                const int target = j.value("bus_out", -1);
                m.buses[static_cast<size_t>(b)].outTarget.store(target < 0 ? 0 : target + 1);
                m.bumpRevision();
                session_.requestRecompile();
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
    svr->Post("/api/slot/sidechain", [this](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            EngineModel& m = session_.model();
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

            auto ref = session_.slotRef(kind, ch);
            if (!ref.slots || idx >= ref.count->load()) { res.status = 400; return; }
            SlotModel& slot = (*ref.slots)[idx];

            // Сайдчейн осмыслен только для детекторных native-ядер.
            const char* t = slot.type.c_str();
            const bool scCapable = std::strcmp(t, "gate") == 0 ||
                                   std::strcmp(t, "comp") == 0 ||
                                   std::strcmp(t, "eq8")  == 0;
            if (!scCapable) {
                res.status = 400;
                res.set_content(R"({"ok":false,"error":"slot kernel has no sidechain"})",
                                "application/json");
                return;
            }

            const bool enabled = j.value("enabled", false);
            const int  source  = j.value("source", -1);

            // Самоссылка и выход за домен — отклоняем явно (иначе цикл
            // всплыл бы только при компиляции).
            if (enabled) {
                if (source < 0 || source >= limit) {
                    res.status = 400;
                    res.set_content(R"({"ok":false,"error":"source out of domain"})",
                                    "application/json");
                    return;
                }
                if (domain == kScDomainStrip && source == ch) {
                    res.status = 400;
                    res.set_content(R"({"ok":false,"error":"self sidechain"})",
                                    "application/json");
                    return;
                }
            }

            const int    oldSource = slot.scSource.load();
            const uint8_t oldDomain = slot.scDomain.load();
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
                                    (slot.scDomain.load() != oldDomain);
            if (structural) {
                m.bumpRevision();
                session_.requestRecompile();
            } else if (const Plan* p = session_.plan()) {
                // Быстрый путь: обновить атомики узла.
                const ChainNode* node = nullptr;
                int count = 0;
                if (kind == "strip" && ch < p->strips.size()) {
                    node = p->strips[ch].chain; count = p->strips[ch].chainCount;
                } else if (kind == "bus" && ch < p->buses.size()) {
                    node = p->buses[ch].chain; count = p->buses[ch].chainCount;
                }
                if (node && idx < count) {
                    ChainNode& nd = const_cast<ChainNode&>(node[idx]);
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
    svr->Post("/api/aux/add", [this](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body.empty() ? "{}" : req.body);
            EngineModel& m = session_.model();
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
            a.toMaster.store(0);      // монитор по умолчанию не в главный выход
            a.faderDb.value.store(0.0f);
            m.auxCount.store(idx + 1);
            m.bumpRevision();
            session_.requestRecompile();
            json r = { { "ok", true }, { "index", idx }, { "send_base", kAuxBase + idx } };
            res.set_content(r.dump(), "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // POST /api/fx/add {"name":"REVERB"} — новый FX-канал (возврат в мастер).
    svr->Post("/api/fx/add", [this](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body.empty() ? "{}" : req.body);
            EngineModel& m = session_.model();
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
            session_.requestRecompile();
            json r = { { "ok", true }, { "index", idx }, { "send_base", kFxBase + idx } };
            res.set_content(r.dump(), "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // POST /api/output/patch {"out":0,"master":true|false,"bus":N|null,"aux":N|null}
    // Назначение источников на физический выход (мониторы, дополнительная пара).
    svr->Post("/api/output/patch", [this](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            EngineModel& m = session_.model();
            const int o = j.value("out", -1);
            if (o < 0 || o >= m.outCount.load()) { res.status = 400; return; }
            OutputModel& out = m.outs[static_cast<size_t>(o)];
            if (j.contains("master")) {
                const bool on = j.value("master", true);
                out.enabled[outSrcMasterL(0)].store(on ? 1 : 0);
                out.enabled[outSrcMasterR(0)].store(on ? 1 : 0);
            }
            if (j.contains("bus")) {
                for (int b = 0; b < kMaxBuses; ++b) out.enabled[outSrcBus(b)].store(0);
                const int b = j.value("bus", -1);
                if (b >= 0 && b < m.busCount.load()) out.enabled[outSrcBus(b)].store(1);
            }
            if (j.contains("aux")) {
                for (int a = 0; a < kMaxAuxes; ++a) out.enabled[outSrcAux(a)].store(0);
                const int a = j.value("aux", -1);
                if (a >= 0 && a < m.auxCount.load()) out.enabled[outSrcAux(a)].store(1);
            }
            out.active.store(1);
            m.bumpRevision();
            session_.requestRecompile();
            res.set_content(R"({"ok":true})", "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // POST /api/output/set {"out":0,"source":2,"enabled":true}
    // Бинарный кросс-поинт матрицы (для вкладки ROUTING/OUT).
    // source: 0=MasterL, 1=MasterR, 2..2+kMaxBuses-1 = шина, далее AUX.
    svr->Post("/api/output/set", [this](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            EngineModel& m = session_.model();
            const int o = j.value("out", -1);
            const int src = j.value("source", -1);
            if (o < 0 || o >= m.outCount.load() || src < 0 || src >= kMaxOutSrc) {
                res.status = 400; return;
            }
            OutputModel& out = m.outs[static_cast<size_t>(o)];
            out.enabled[src].store(j.value("enabled", false) ? 1 : 0);
            out.active.store(1);
            m.bumpRevision();
            session_.requestRecompile();
            res.set_content(R"({"ok":true})", "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // GET /api/routing — снимок для вкладки ROUTING: входы/выходы, каналы
    // (вход+группа), шины, AUX/FX, кросс-поинты выходов.
    svr->Get("/api/routing", [this](const httplib::Request& req, httplib::Response& res) {
        (void)req;
        EngineModel& m = session_.model();
        const auto st = session_.status();
        json channels = json::array();
        for (int i = 0; i < m.stripCount.load(); ++i) {
            const auto& s = m.strips[static_cast<size_t>(i)];
            if (!s.active.load()) continue;
            channels.push_back({ { "id", i }, { "name", s.name },
                                 { "input", s.physInput.load(std::memory_order_relaxed) },
                                 { "stereo", !!s.stereo.load(std::memory_order_relaxed) },
                                 { "group", s.groupAssign.load(std::memory_order_relaxed) } });
        }
        json buses = json::array();
        for (int b = 0; b < m.busCount.load(); ++b) {
            buses.push_back({ { "id", b }, { "name", m.buses[static_cast<size_t>(b)].name } });
        }
        json auxes = json::array();
        for (int a = 0; a < m.auxCount.load(); ++a) {
            auxes.push_back({ { "id", a }, { "name", m.auxes[static_cast<size_t>(a)].name } });
        }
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
                             { "enabled", en } });
        }
        json j = { { "numInputs", st.inCh }, { "numOutputs", st.outCh },
                   { "channels", channels }, { "buses", buses },
                   { "auxes", auxes }, { "fx", fx }, { "outs", outs },
                   { "numBusSrc", kMaxBuses }, { "numAuxSrc", kMaxAuxes } };
        res.set_header("Cache-Control", "no-store");
        res.set_content(j.dump(), "application/json");
    });
    // плюс нативные ядра — источник для диалога выбора плагина в UI.
    svr->Get("/api/plugins", [](const httplib::Request&, httplib::Response& res) {
        json list = json::array();
        for (const auto& p : clap::scanDefault()) {
            list.push_back({ { "kind", "clap" }, { "id", p.id }, { "name", p.name },
                             { "vendor", p.vendor }, { "version", p.version },
                             { "path", p.path } });
        }
        json natives = json::array();
        for (const auto& k : nativeKernelCatalog()) {
            natives.push_back({ { "kind", "native" }, { "type", k.type },
                                { "name", k.name }, { "vendor", "MIX.G" },
                                { "params", k.params } });
        }
        json j = { { "plugins", list }, { "natives", natives } };
        res.set_content(j.dump(), "application/json");
    });

    // --- Сессии: сохранение и загрузка раскладки ---
    // GET  /api/session/list — список с метаданными (дата, размер).
svr->Get("/api/session/list", [](const httplib::Request&, httplib::Response& res) {
        const std::string dir = SessionStore::defaultDir();
        json items = json::array();
        std::error_code ec;
        for (const auto& name : SessionStore::list(dir)) {
            json it = { { "name", name } };
            const std::string path = dir + "/" + name + ".json";
            if (auto sz = std::filesystem::file_size(path, ec); !ec) it["size"] = sz;
            // Время изменения — чтобы в списке было видно, что свежее.
            // Пересчёт file_time -> system_clock разницей «сейчас», без
            // clock_cast (есть не во всех GCC).
            if (auto t = std::filesystem::last_write_time(path, ec); !ec) {
                const auto nowFile = std::filesystem::file_time_type::clock::now();
                const auto nowSys  = std::chrono::system_clock::now();
                const auto delta   = nowSys.time_since_epoch() - nowFile.time_since_epoch();
                const auto secs = std::chrono::duration_cast<std::chrono::seconds>(
                                      t.time_since_epoch() + delta).count();
                it["modified"] = secs;
            }
            items.push_back(std::move(it));
        }
        json j = { { "dir", dir }, { "sessions", SessionStore::list(dir) },
                   { "items", items } };
        res.set_content(j.dump(), "application/json");
    });

    // DELETE /api/session/remove?name=live-01 — удалить сессию с диска.
svr->Delete("/api/session/remove", [](const httplib::Request& req, httplib::Response& res) {
        const std::string name = req.has_param("name") ? req.get_param_value("name") : "";
        if (name.empty()) { res.status = 400; return; }
        const std::string base = SessionStore::defaultDir() + "/" + name;
        std::error_code ec;
        const bool a = std::filesystem::remove(base + ".json", ec);
        std::filesystem::remove(base + ".json.bak", ec);
        if (!a) {
            res.status = 404;
            json e = { { "ok", false }, { "error", "no such session" } };
            res.set_content(e.dump(), "application/json");
            return;
        }
        res.set_content(R"({"ok":true})", "application/json");
    });

    // POST /api/session/save {"name":"live-01","layout":{...}}
    svr->Post("/api/session/save", [this](const httplib::Request& req, httplib::Response& res) {
        try {
            const auto j = json::parse(req.body);
            const std::string name = j.value("name", "default");
            const std::string dir  = SessionStore::defaultDir();
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            std::string err;
            SessionStore store(session_);
            const std::string path = dir + "/" + name + ".json";
            if (!store.save(path, err, j.contains("layout") ? &j["layout"] : nullptr)) {
                res.status = 400;
                json e = { { "ok", false }, { "error", err } };
                res.set_content(e.dump(), "application/json");
                return;
            }
            json r = { { "ok", true }, { "path", path } };
            res.set_content(r.dump(), "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // GET /api/session/layout?name=live-01 — только раскладка UI.
    svr->Get("/api/session/layout", [this](const httplib::Request& req, httplib::Response& res) {
        const std::string name = req.has_param("name") ? req.get_param_value("name") : "";
        if (name.empty()) { res.status = 400; return; }
        const std::string path = SessionStore::defaultDir() + "/" + name + ".json";
        std::string err;
        SessionStore store(session_);
        json layout;
        if (!store.readLayout(path, layout, err)) {
            res.status = 404;
            json e = { { "ok", false }, { "error", err } };
            res.set_content(e.dump(), "application/json");
            return;
        }
        json r = { { "ok", true }, { "layout", layout } };
        res.set_content(r.dump(), "application/json");
    });

    // POST /api/session/load {"name":"live-01"}
    svr->Post("/api/session/load", [this](const httplib::Request& req, httplib::Response& res) {
        try {
            const auto j = json::parse(req.body);
            const std::string name = j.value("name", "");
            if (name.empty()) { res.status = 400; return; }
            const std::string path = SessionStore::defaultDir() + "/" + name + ".json";
            std::string err;
            SessionStore store(session_);
            if (!store.load(path, err)) {
                res.status = 400;
                json e = { { "ok", false }, { "error", err } };
                res.set_content(e.dump(), "application/json");
                return;
            }
            res.set_content(R"({"ok":true})", "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // POST /api/slot/add_plugin {"ch":0,"kind":"strip","plugin":{"path":"...","id":"..."}}
    // В слот кладётся CLAP-плагин; тип слота "clap:<path>:<id>".
    svr->Post("/api/slot/add_plugin", [this](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            EngineModel& m = session_.model();
            const int ch = j.value("ch", -1);
            const std::string kind = j.value("kind", "strip");
            if (!j.contains("plugin")) { res.status = 400; return; }
            const std::string path = j["plugin"].value("path", "");
            const std::string id   = j["plugin"].value("id", "");

            std::string err;
            auto ref = session_.slotRef(kind, ch);
            if (ref.slots && (path.empty() || id.empty())) {
                res.status = 400;
                res.set_content(R"({"ok":false,"error":"path and id required"})", "application/json");
                return;
            }
            if (!ref.slots) {
                res.status = 400;
                res.set_content(R"({"ok":false,"error":"unknown entity"})", "application/json");
                return;
            }
            const int n = ref.count->load();
            if (n >= kMaxSlots) {
                res.status = 400;
                res.set_content(R"({"ok":false,"error":"max slots"})", "application/json");
                return;
            }

            // Плагин проверяем ДО модели: битый .clap не должен попадать
            // в слот — иначе пересборка плана молча пропустит слот, и UI
            // покажет плагин, которого на самом деле нет.
            std::string probeErr;
            void* probe = clap::makeClapKernelState(path, id, m.sampleRate, m.period, &probeErr);
            if (!probe) {
                res.status = 400;
                json e = { { "ok", false }, { "error", probeErr.empty() ? "plugin load failed" : probeErr } };
                res.set_content(e.dump(), "application/json");
                return;
            }
            freeKernelState(&clap::clapKernelDesc(), probe);

            SlotModel& slot = (*ref.slots)[n];
            slot.type = "clap:" + path + ":" + id;
            slot.pluginId = id;
            slot.bypass.store(0);
            slot.valueCount.store(0);
            ref.count->store(n + 1);
            m.bumpRevision();
            session_.requestRecompile();
            json r = { { "ok", true }, { "slot", n } };
            res.set_content(r.dump(), "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // GET /api/slot/params?kind=strip&ch=0&slot=0
    // Параметры CLAP-плагина в слоте: id/имя/диапазон/текущее значение.
    svr->Get("/api/slot/params", [this](const httplib::Request& req, httplib::Response& res) {
        const std::string kind = req.has_param("kind") ? req.get_param_value("kind") : "strip";
        const int ch   = req.has_param("ch")   ? std::stoi(req.get_param_value("ch"))   : -1;
        const int slot = req.has_param("slot") ? std::stoi(req.get_param_value("slot")) : -1;

        auto ref = session_.slotRef(kind, ch);
        if (!ref.slots || slot < 0 || slot >= ref.count->load()) { res.status = 400; return; }
        // Значения нативных параметров — из модели слота (живой источник).
        const SlotModel& sm = (*ref.slots)[slot];
        const int smValues = sm.valueCount.load();

        json list = json::array();
        // Живой экземпляр плагина берём из опубликованного плана — только
        // там он существует после компиляции.
        if (const Plan* p = session_.plan()) {
            const ChainNode* node = nullptr;
            int count = 0;
            if (kind == "strip" && ch < p->strips.size()) {
                node = p->strips[ch].chain; count = p->strips[ch].chainCount;
            } else if (kind == "bus" && ch < p->buses.size()) {
                node = p->buses[ch].chain;  count = p->buses[ch].chainCount;
            } else if (kind == "aux" && ch < p->auxes.size()) {
                node = p->auxes[ch].chain;  count = p->auxes[ch].chainCount;
            } else if (kind == "fx" && ch < p->fx.size()) {
                node = p->fx[ch].chain;     count = p->fx[ch].chainCount;
            } else if (kind == "master") {
                node = p->master.chain;      count = p->master.chainCount;
            }
            if (node && slot < count) {
                // CLAP — только если ЭТО CLAP-слот (по типу из модели).
                // instanceOf на state нативного ядра — другой тип: был segfault.
                if (isClapSlotType(sm.type.c_str())) {
                    if (clap::Instance* inst = clap::instanceOf(node[slot].state)) {
                        int i = 0;
                        for (const auto& pi : inst->params()) {
                            list.push_back({ { "index", i++ }, { "id", pi.id },
                                             { "name", pi.name.empty() ? ("P" + std::to_string(pi.id)) : pi.name },
                                             { "min", pi.min }, { "max", pi.max },
                                             { "def", pi.def }, { "flags", pi.flags },
                                             { "value", inst->getParam(pi.id) } });
                        }
                    }
                } else if (node[slot].desc) {
                    // Нативное ядро — тот же формат, что у CLAP (универсально).
                    // index = позиция (== id ядра), плюс kind/log/unit для UI.
                    const KernelDesc* kd = node[slot].desc;
                    for (int i = 0; i < kd->n_params; ++i) {
                        const ParamDesc& pd = kd->params[i];
                        list.push_back({ { "index", i }, { "id", i },
                                         { "name", pd.name ? pd.name : ("P" + std::to_string(i)) },
                                         { "min", pd.min }, { "max", pd.max },
                                         { "def", pd.def },
                                         { "flags", static_cast<uint32_t>(pd.kind == 1 ? (1u << 8) : 0) },
                                         { "log", pd.log != 0 },
                                         { "unit", pd.unit ? pd.unit : "" },
                                         { "kind", static_cast<int>(pd.kind) },
                                         { "desc", pd.desc ? pd.desc : "" },
                                         { "value", i < smValues ? sm.values[i].value.load() : pd.def } });
                    }
                }
            }
        }
        json r = { { "ok", true }, { "params", list } };
        res.set_content(r.dump(), "application/json");
    });

    // GET /api/slot/meters?kind=strip&ch=0&slot=0 — метры ядра слота
    // (GR EQ/Gate, огибающая и open гейта) для живых графиков.
    svr->Get("/api/slot/meters", [this](const httplib::Request& req, httplib::Response& res) {
        const std::string kind = req.has_param("kind") ? req.get_param_value("kind") : "strip";
        const int ch   = req.has_param("ch")   ? std::stoi(req.get_param_value("ch"))   : -1;
        const int slot = req.has_param("slot") ? std::stoi(req.get_param_value("slot")) : -1;

        json meters = json::array();
        if (const Plan* p = session_.plan()) {
            const ChainNode* node = nullptr;
            int count = 0;
            if (kind == "strip" && ch < p->strips.size()) { node = p->strips[ch].chain; count = p->strips[ch].chainCount; }
            else if (kind == "bus" && ch < p->buses.size()) { node = p->buses[ch].chain; count = p->buses[ch].chainCount; }
            else if (kind == "aux" && ch < p->auxes.size()) { node = p->auxes[ch].chain; count = p->auxes[ch].chainCount; }
            else if (kind == "fx"  && ch < p->fx.size())    { node = p->fx[ch].chain;    count = p->fx[ch].chainCount; }
            else if (kind == "master")                    { node = p->master.chain;    count = p->master.chainCount; }
            if (node && slot >= 0 && slot < count) {
                const int mn = node[slot].meterCount.load(std::memory_order_relaxed);
                for (int m = 0; m < mn; ++m)
                    meters.push_back(node[slot].meterOut[m].load(std::memory_order_relaxed));
            }
        }
        json r = { { "ok", true }, { "meters", meters } };
        res.set_header("Cache-Control", "no-store");
        res.set_content(r.dump(), "application/json");
    });

    // Найти узел цепочки слота (control-поток) для динамических графиков.
    auto slotNode = [this](const std::string& kind, int ch, int slot) -> const ChainNode* {
        const Plan* p = session_.plan();
        if (!p) return nullptr;
        const ChainNode* node = nullptr; int count = 0;
        if (kind == "strip" && ch < (int)p->strips.size()) { node = p->strips[ch].chain; count = p->strips[ch].chainCount; }
        else if (kind == "bus" && ch < (int)p->buses.size()) { node = p->buses[ch].chain; count = p->buses[ch].chainCount; }
        else if (kind == "aux" && ch < (int)p->auxes.size()) { node = p->auxes[ch].chain; count = p->auxes[ch].chainCount; }
        else if (kind == "fx" && ch < (int)p->fx.size()) { node = p->fx[ch].chain; count = p->fx[ch].chainCount; }
        else if (kind == "master") { node = p->master.chain; count = p->master.chainCount; }
        if (!node || slot < 0 || slot >= count) return nullptr;
        return &node[slot];
    };
    // GET /api/slot/plots?kind&ch&slot — описания динамических графиков ядра.
    svr->Get("/api/slot/plots", [this, slotNode](const httplib::Request& req, httplib::Response& res) {
        const std::string kind = req.has_param("kind") ? req.get_param_value("kind") : "strip";
        const int ch = req.has_param("ch") ? std::stoi(req.get_param_value("ch")) : -1;
        const int slot = req.has_param("slot") ? std::stoi(req.get_param_value("slot")) : -1;
        json list = json::array();
        if (const ChainNode* nd = slotNode(kind, ch, slot)) {
            if (nd->desc && nd->desc->plots) {
                for (int i = 0; i < nd->desc->n_plots; ++i) {
                    const PlotDesc& pd = nd->desc->plots[i];
                    list.push_back({ { "index", i }, { "name", pd.name ? pd.name : "Plot" },
                                     { "kind", (int)pd.kind }, { "arg0", pd.arg0 }, { "arg1", pd.arg1 },
                                     { "points", (int)pd.points } });
                }
            }
        }
        res.set_header("Cache-Control", "no-store");
        res.set_content(json{ { "ok", true }, { "plots", list } }.dump(), "application/json");
    });
    // GET /api/slot/plot?kind&ch&slot&index&points — данные одного графика.
    svr->Get("/api/slot/plot", [this, slotNode](const httplib::Request& req, httplib::Response& res) {
        const std::string kind = req.has_param("kind") ? req.get_param_value("kind") : "strip";
        const int ch = req.has_param("ch") ? std::stoi(req.get_param_value("ch")) : -1;
        const int slot = req.has_param("slot") ? std::stoi(req.get_param_value("slot")) : -1;
        const int index = req.has_param("index") ? std::stoi(req.get_param_value("index")) : 0;
        int points = req.has_param("points") ? std::stoi(req.get_param_value("points")) : 256;
        points = std::max(2, std::min(points, 2048));
        json data = json::array();
        if (const ChainNode* nd = slotNode(kind, ch, slot)) {
            if (nd->desc && nd->desc->plot && nd->state && index < nd->desc->n_plots) {
                std::vector<float> buf(static_cast<size_t>(points), 0.f);
                if (nd->desc->plot(nd->state, index, buf.data(), points))
                    for (float v : buf) data.push_back(v);
            }
        }
        res.set_header("Cache-Control", "no-store");
        res.set_content(json{ { "ok", true }, { "data", data } }.dump(), "application/json");
    });
    // GET /api/slot/capture?kind&ch&slot&max — сырой снимок (волна/огибающая).
    svr->Get("/api/slot/capture", [this, slotNode](const httplib::Request& req, httplib::Response& res) {
        const std::string kind = req.has_param("kind") ? req.get_param_value("kind") : "strip";
        const int ch = req.has_param("ch") ? std::stoi(req.get_param_value("ch")) : -1;
        const int slot = req.has_param("slot") ? std::stoi(req.get_param_value("slot")) : -1;
        int maxN = req.has_param("max") ? std::stoi(req.get_param_value("max")) : 1024;
        maxN = std::max(2, std::min(maxN, 8192));
        json data = json::array();
        if (const ChainNode* nd = slotNode(kind, ch, slot)) {
            if (nd->desc && nd->desc->capture && nd->state) {
                std::vector<float> buf(static_cast<size_t>(maxN), 0.f);
                const int got = nd->desc->capture(nd->state, buf.data(), maxN);
                for (int i = 0; i < got; ++i) data.push_back(buf[i]);
            }
        }
        res.set_header("Cache-Control", "no-store");
        res.set_content(json{ { "ok", true }, { "data", data } }.dump(), "application/json");
    });
    // GET  ?kind&ch&slot&key      → {ok,value} (пусто если нет)
    // POST {kind,ch,slot,key,value} → записать ключ (AmpForge грузит WAV/NAM)
    auto findClapInstance = [this](const std::string& kind, int ch, int slot) -> clap::Instance* {
        const Plan* p = session_.plan();
        if (!p) return nullptr;
        const ChainNode* node = nullptr; int count = 0;
        if (kind == "strip" && ch < (int)p->strips.size()) { node = p->strips[ch].chain; count = p->strips[ch].chainCount; }
        else if (kind == "bus" && ch < (int)p->buses.size()) { node = p->buses[ch].chain; count = p->buses[ch].chainCount; }
        else if (kind == "aux" && ch < (int)p->auxes.size()) { node = p->auxes[ch].chain; count = p->auxes[ch].chainCount; }
        else if (kind == "fx" && ch < (int)p->fx.size()) { node = p->fx[ch].chain; count = p->fx[ch].chainCount; }
        else if (kind == "master") { node = p->master.chain; count = p->master.chainCount; }
        if (!node || slot < 0 || slot >= count) return nullptr;
        return clap::instanceOf(node[slot].state);
    };
    svr->Get("/api/slot/state", [this, findClapInstance](const httplib::Request& req, httplib::Response& res) {
        const std::string kind = req.has_param("kind") ? req.get_param_value("kind") : "strip";
        const int ch = req.has_param("ch") ? std::stoi(req.get_param_value("ch")) : -1;
        const int slot = req.has_param("slot") ? std::stoi(req.get_param_value("slot")) : -1;
        const std::string key = req.has_param("key") ? req.get_param_value("key") : "";
        json r = { { "ok", true }, { "value", "" } };
        if (clap::Instance* inst = findClapInstance(kind, ch, slot)) {
            if (!key.empty()) r["value"] = inst->getStateKey(key);
        } else {
            r["ok"] = false; r["error"] = "not a clap slot";
        }
        res.set_content(r.dump(), "application/json");
    });
    svr->Post("/api/slot/state", [this, findClapInstance](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            const std::string kind = j.value("kind", "strip");
            const int ch = j.value("ch", -1);
            const int slot = j.value("slot", -1);
            const std::string key = j.value("key", "");
            const std::string value = j.value("value", "");
            clap::Instance* inst = findClapInstance(kind, ch, slot);
            if (!inst || key.empty()) {
                res.status = 400;
                res.set_content(R"({"ok":false,"error":"bad slot/key"})", "application/json");
                return;
            }
            const bool ok = inst->setStateKey(key, value);
            json r = { { "ok", ok } };
            res.set_content(r.dump(), "application/json");
        } catch (...) {
            res.status = 400;
            res.set_content(R"({"ok":false})", "application/json");
        }
    });

    // POST /api/slot/state/upload — тело = байты файла, ?ext=.wav|.nam&name=…
    // Сохраняет файл в ~/.local/share/mixg/uploads и возвращает серверный путь
    // (браузер не знает абсолютный путь локального файла — поэтому раньше
    // грузим на сервер, затем UI пишет этот путь в state-ключ плагина).
    svr->Post("/api/slot/state/upload", [](const httplib::Request& req, httplib::Response& res) {
        try {
            const std::string ext = req.has_param("ext") ? req.get_param_value("ext") : ".bin";
            std::string name = req.has_param("name") ? req.get_param_value("name") : "upload";
            // безобидная нормализация имени
            for (auto& ch2 : name) if (ch2 == '/' || ch2 == '\\' || ch2 == ':') ch2 = '_';
            if (name.empty()) name = "upload";
            const char* home = std::getenv("HOME");
            std::string dir = std::string(home ? home : ".") + "/.local/share/mixg/uploads";
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            const std::string path = dir + "/" + name + (ext.empty() || ext[0] == '.' ? ext : "." + ext);
            std::ofstream f(path, std::ios::binary | std::ios::trunc);
            if (!f) { res.status = 500; res.set_content(R"({"ok":false,"error":"write"})", "application/json"); return; }
            f.write(req.body.data(), static_cast<std::streamsize>(req.body.size()));
            f.close();
            json r = { { "ok", true }, { "path", path } };
            res.set_content(r.dump(), "application/json");
        } catch (...) {
            res.status = 400; res.set_content(R"({"ok":false})", "application/json");
        }
    });

    // GET /api/slot/outputs?kind&ch&slot — живые значения output-параметров
    // CLAP-плагина (read-only: input_level, cpu, tuner). Для AmpForge.
    svr->Get("/api/slot/outputs", [this, findClapInstance](const httplib::Request& req, httplib::Response& res) {
        const std::string kind = req.has_param("kind") ? req.get_param_value("kind") : "strip";
        const int ch = req.has_param("ch") ? std::stoi(req.get_param_value("ch")) : -1;
        const int slot = req.has_param("slot") ? std::stoi(req.get_param_value("slot")) : -1;
        json out = json::object();
        if (clap::Instance* inst = findClapInstance(kind, ch, slot)) {
            for (const auto& p : inst->params()) {
                if (p.flags & (1u << 3))          // CLAP_PARAM_IS_READONLY (output)
                    out[std::to_string(p.id)] = inst->getParam(p.id);
            }
        }
        json r = { { "ok", true }, { "outputs", out } };
        res.set_header("Cache-Control", "no-store");
        res.set_content(r.dump(), "application/json");
    });
    // Отдаёт только метры и клипы — лёгкий ответ без всего состояния.
    svr->Get("/api/meters", [this](const httplib::Request&, httplib::Response& res) {
        const Plan* p = session_.plan();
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
        json master = { { "db", p ? session_.masterMeterDb() : -60.0f } };
        if (p) {
            master["dbL"] = p->master.masterPeakL.load(std::memory_order_relaxed);
            master["dbR"] = p->master.masterPeakR.load(std::memory_order_relaxed);
            master["clip"] = p->master.masterClip.load(std::memory_order_relaxed) != 0;
            master["truePeakDb"] = p->master.masterTruePeakDb.load(std::memory_order_relaxed);
            master["tpClip"] = p->master.masterTpClip.load(std::memory_order_relaxed) != 0;
            master["kmeterDb"] = p->master.masterKmeterDb.load(std::memory_order_relaxed);
            master["lufsM"] = p->master.lufsMomentary.load(std::memory_order_relaxed);
            master["lufsS"] = p->master.lufsShort.load(std::memory_order_relaxed);
            master["lufsI"] = p->master.lufsIntegrated.load(std::memory_order_relaxed);
        }
        json j = { { "strips", strips }, { "buses", buses },
                   { "auxes", auxes }, { "fx", fx }, { "master", master } };
        res.set_header("Cache-Control", "no-store");
        res.set_content(j.dump(), "application/json");
    });

    // POST /api/clip/clear — погасить лампочки клипа (все).
    svr->Post("/api/clip/clear", [this](const httplib::Request&, httplib::Response& res) {
        session_.clearClips();
        res.set_content(R"({"ok":true})", "application/json");
    });

    // Отдаём статику UI. Путь ищем относительно бинарника и CWD:
    //   ./web (запуск из корня репо) и ../web (запуск из build/).
    for (const char* dir : { "web", "../web" }) {
        if (svr->set_mount_point("/", dir)) break;
    }
    // UI — код, который меняется вместе с движком. Без no-store браузер
    // держит старые .js и «EDIT не работает» — это была именно кэш-копия.
    svr->set_post_routing_handler([](const httplib::Request&, httplib::Response& res) {
        res.set_header("Cache-Control", "no-store, no-cache, must-revalidate");
        res.set_header("Pragma", "no-cache");
    });
    // Корень → UI микшера.
    svr->Get("/", [](const httplib::Request&, httplib::Response& res) {
        res.set_redirect("/ui/index.html");
    });

    std::thread([this, svr, bindAddr, port]() {
        svr->listen(bindAddr.c_str(), port);
    }).detach();

    (void)err;
    return true;
}

void Api::stop() {
    if (server_) {
        static_cast<httplib::Server*>(server_)->stop();
        delete static_cast<httplib::Server*>(server_);
        server_ = nullptr;
    }
}

} // namespace mixg
