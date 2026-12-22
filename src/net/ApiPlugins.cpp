// MIX.G — HTTP-роуты плагинов/слотов. Вынесено из Api::start (см. ApiPlugins.h).
#include "net/ApiPlugins.h"

#include "control/Session.h"
#include "clap/PluginBridge.h"
#include "clap/Scanner.h"
#include "plan/KernelRegistry.h"
#include "dsp/CabIr.h"

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <string>
#include <vector>
#include <atomic>
#include <mutex>
#include <thread>
#include <set>
#include <filesystem>

namespace fs = std::filesystem;

using json = nlohmann::json;

namespace mixg::api {
namespace {

// Состояние фонового сканирования плагинов (для прогресс-бара на старте).
struct ScanState {
    std::mutex mtx;
    std::thread worker;
    std::atomic<bool> running{false};
    std::atomic<int>  total{0};
    std::atomic<int>  done{0};
    std::string phase = "idle";      // idle|scanning|done|error
    json        found = json::array();
    std::string error;
};
ScanState& scanState() { static ScanState s; return s; }

// Найти узел цепочки слота (control-поток) для динамических графиков.
// slot — МОДЕЛЬНЫЙ индекс; в chain маппится через chainIndexForSlot (пустые
// слоты не создают узлов — chain плотный).
const ChainNode* slotNode(Session& session, const std::string& kind, int ch, int slot) {
    const Plan* p = session.plan();
    if (!p) return nullptr;
    const ChainNode* node = nullptr; int count = 0;
    if (kind == "strip" && ch < (int)p->strips.size()) { node = p->strips[ch].chain; count = p->strips[ch].chainCount; }
    else if (kind == "bus" && ch < (int)p->buses.size()) { node = p->buses[ch].chain; count = p->buses[ch].chainCount; }
    else if (kind == "aux" && ch < (int)p->auxes.size()) { node = p->auxes[ch].chain; count = p->auxes[ch].chainCount; }
    else if (kind == "fx" && ch < (int)p->fx.size()) { node = p->fx[ch].chain; count = p->fx[ch].chainCount; }
    else if (kind == "master") { node = p->master.chain; count = p->master.chainCount; }
    else if (kind == "monomaster") { if (!p->monoMaster.mono) return nullptr; node = p->monoMaster.chain; count = p->monoMaster.chainCount; }
    if (!node || slot < 0) return nullptr;
    const int pos = session.chainIndexForSlot(kind, ch, slot);
    if (pos < 0 || pos >= count) return nullptr;
    return &node[pos];
}

} // namespace

void registerPluginRoutes(httplib::Server* svr, Session& session) {
    // GET /api/ir/list — список импульсов кабинетов (~/.config/mixg/ir) для
    // слота ircab. Файлы — имена внутри каталога; индекс = порядок в списке.
    svr->Get("/api/ir/list", [](const httplib::Request&, httplib::Response& res) {
        json items = json::array();
        for (const auto& f : dsp::cabIrList()) items.push_back(f);
        json r = { { "ok", true }, { "dir", dsp::cabIrDir() }, { "items", items } };
        res.set_content(r.dump(), "application/json");
    });

    // GET /api/ir/wave?idx=N&bins=128 — пики импульса для отрисовки формы волны.
    svr->Get("/api/ir/wave", [](const httplib::Request& req, httplib::Response& res) {
        const int idx  = req.has_param("idx") ? std::stoi(req.get_param_value("idx")) : 0;
        const int bins = req.has_param("bins") ? std::stoi(req.get_param_value("bins")) : 128;
        std::vector<float> pk(static_cast<size_t>(bins), 0.f);
        const int n = dsp::cabIrWave(idx, pk.data(), bins);
        json arr = json::array();
        for (int i = 0; i < n; ++i) arr.push_back(json(std::round(pk[static_cast<size_t>(i)] * 1000.0f) / 1000.0f));
        json r = { { "ok", true }, { "idx", idx }, { "bins", bins }, { "peaks", arr } };
        res.set_content(r.dump(), "application/json");
    });

    // POST /api/ir/upload — multipart (file) или JSON {"path": ...}: положить
    // импульс в каталог ~/.config/mixg/ir. Имя файла — из field.
    svr->Post("/api/ir/upload", [](const httplib::Request& req, httplib::Response& res) {
        std::string name, content;
        if (req.is_multipart_form_data()) {
            if (!req.form.has_file("file")) { res.status = 400; res.set_content(R"({"error":"no file field"})", "application/json"); return; }
            const auto fd = req.form.get_file("file");
            name = fd.filename.empty() ? "ir.wav" : fd.filename;
            content.assign(fd.content.begin(), fd.content.end());
        } else {
            res.status = 400; res.set_content(R"({"error":"multipart file required"})", "application/json"); return;
        }
        std::error_code ec;
        fs::create_directories(dsp::cabIrDir(), ec);
        std::string safe;
        for (char c : name) {
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                c == '_' || c == '-' || c == '.' || c == ' ') safe.push_back(c);
        }
        if (safe.empty()) safe = "ir.wav";
        const std::string path = std::string(dsp::cabIrDir()) + "/" + safe;
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        if (!out) { res.status = 500; res.set_content(R"({"error":"save failed"})", "application/json"); return; }
        json r = { { "ok", true }, { "name", safe }, { "items", dsp::cabIrList() } };
        res.set_content(r.dump(), "application/json");
    });

    // GET /api/plugins — список CLAP-плагинов + нативные ядра (диалог выбора).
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

    // POST /api/plugins/scan — запустить фоновое сканирование CLAP-плагинов.
    // UI опрашивает /api/plugins/scan/status для прогресс-бара.
    svr->Post("/api/plugins/scan", [](const httplib::Request&, httplib::Response& res) {
        ScanState& st = scanState();
        if (st.running.load()) {
            res.set_content(R"({"ok":true,"reason":"already running"})", "application/json");
            return;
        }
        if (st.worker.joinable()) st.worker.join();
        {
            std::lock_guard<std::mutex> lk(st.mtx);
            st.phase = "scanning";
            st.found = json::array();
            st.error.clear();
        }
        st.done.store(0);
        st.total.store(0);
        st.running.store(true);
        st.worker = std::thread([]() {
            ScanState& s = scanState();
            try {
                // Сначала соберём список .clap-файлов по всем путям —
                // так total известен и прогресс честный.
                std::vector<std::string> files;
                std::error_code ec;
                for (const std::string& dir : clap::defaultSearchPaths()) {
                    if (fs::is_regular_file(dir, ec)) {
                        if (dir.size() > 5 && dir.compare(dir.size() - 5, 5, ".clap") == 0)
                            files.push_back(dir);
                        continue;
                    }
                    if (!fs::is_directory(dir, ec)) continue;
                    for (const auto& e : fs::recursive_directory_iterator(dir, ec)) {
                        if (!e.is_regular_file(ec)) continue;
                        const std::string f = e.path().string();
                        if (f.size() > 5 && f.compare(f.size() - 5, 5, ".clap") == 0)
                            files.push_back(f);
                    }
                }
                s.total.store(static_cast<int>(files.size()));
                std::set<std::string> seen;
                for (const std::string& f : files) {
                    for (const auto& p : clap::scanPath(f)) {
                        const std::string key = p.id + "|" + p.path;
                        if (!seen.insert(key).second) continue;
                        std::lock_guard<std::mutex> lk(s.mtx);
                        s.found.push_back({ { "kind", "clap" }, { "id", p.id }, { "name", p.name },
                                            { "vendor", p.vendor }, { "version", p.version },
                                            { "path", p.path } });
                    }
                    s.done.fetch_add(1);
                }
                std::lock_guard<std::mutex> lk(s.mtx);
                s.phase = "done";
            } catch (const std::exception& e) {
                std::lock_guard<std::mutex> lk(s.mtx);
                s.phase = "error";
                s.error = e.what();
            }
            s.running.store(false);
        });
        res.set_content(R"({"ok":true})", "application/json");
    });

    // GET /api/plugins/scan/status — прогресс фонового сканирования.
    svr->Get("/api/plugins/scan/status", [](const httplib::Request&, httplib::Response& res) {
        ScanState& s = scanState();
        std::lock_guard<std::mutex> lk(s.mtx);
        // Нативные ядра — мгновенно, всегда доступны.
        json natives = json::array();
        for (const auto& k : nativeKernelCatalog()) {
            natives.push_back({ { "kind", "native" }, { "type", k.type },
                                { "name", k.name }, { "vendor", "MIX.G" },
                                { "params", k.params } });
        }
        json j = {
            { "ok", true },
            { "phase", s.phase },
            { "running", s.running.load() },
            { "done",   s.done.load() },
            { "total",  s.total.load() },
            { "count",  static_cast<int>(s.found.size()) },
            { "plugins", s.found },
            { "natives", natives },
        };
        if (!s.error.empty()) j["error"] = s.error;
        res.set_header("Cache-Control", "no-store");
        res.set_content(j.dump(), "application/json");
    });

    // POST /api/slot/add_plugin {"ch":0,"kind":"strip","plugin":{"path":"...","id":"..."}}
    // В слот кладётся CLAP-плагин; тип слота "clap:<path>:<id>".
    svr->Post("/api/slot/add_plugin", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            EngineModel& m = session.model();
            const int ch = j.value("ch", -1);
            const std::string kind = j.value("kind", "strip");
            if (!j.contains("plugin")) { res.status = 400; return; }
            const std::string path = j["plugin"].value("path", "");
            const std::string id   = j["plugin"].value("id", "");

            auto ref = session.slotRef(kind, ch);
            if (!ref.slots) {
                res.status = 400;
                res.set_content(json{{ "ok", false },
                    { "error", "add_plugin: сущность не найдена (kind=" + kind +
                                 ", ch=" + std::to_string(ch) +
                                 "). Обновите состояние UI." }}.dump(), "application/json");
                return;
            }
            if (ref.slots && (path.empty() || id.empty())) {
                res.status = 400;
                res.set_content(json{{ "ok", false },
                    { "error", "add_plugin: нужны path и id CLAP-плагина" }}.dump(), "application/json");
                return;
            }
            const int n = ref.count->load();
            if (n >= kMaxSlots && !j.contains("slot")) {
                res.status = 400;
                res.set_content(R"({"ok":false,"error":"max slots"})", "application/json");
                return;
            }
            // Позиция: явный "slot" или первый свободный.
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
                    { "error", "add_plugin: неверный слот " + std::to_string(pos) }}.dump(),
                    "application/json");
                return;
            }

            // Плагин проверяем ДО модели: битый .clap не должен попадать в слот.
            std::string probeErr;
            void* probe = clap::makeClapKernelState(path, id, m.sampleRate, m.period, &probeErr);
            if (!probe) {
                res.status = 400;
                json e = { { "ok", false }, { "error", probeErr.empty() ? "plugin load failed" : probeErr } };
                res.set_content(e.dump(), "application/json");
                return;
            }
            freeKernelState(&clap::clapKernelDesc(), probe);

            SlotModel& slot = (*ref.slots)[pos];
            slot.type = "clap:" + path + ":" + id;
            slot.pluginId = id;
            slot.bypass.store(0);
            slot.valueCount.store(0);
            slot.resetSidechain();   // ключ по умолчанию OFF
            if (pos + 1 > n) ref.count->store(pos + 1);
            m.bumpRevision();
            session.requestRecompile();
            json r = { { "ok", true }, { "slot", n } };
            res.set_content(r.dump(), "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // GET /api/slot/params?kind=strip&ch=0&slot=0 — параметры слота.
    svr->Get("/api/slot/params", [&session](const httplib::Request& req, httplib::Response& res) {
        const std::string kind = req.has_param("kind") ? req.get_param_value("kind") : "strip";
        const int ch   = req.has_param("ch")   ? std::stoi(req.get_param_value("ch"))   : -1;
        const int slot = req.has_param("slot") ? std::stoi(req.get_param_value("slot")) : -1;

        auto ref = session.slotRef(kind, ch);
        if (!ref.slots || slot < 0 || slot >= ref.count->load()) { res.status = 400; return; }
        const SlotModel& sm = (*ref.slots)[slot];
        const int smValues = sm.valueCount.load();

        json list = json::array();
        if (const Plan* p = session.plan()) {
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
            } else if (kind == "monomaster") {
                node = p->monoMaster.chain;  count = p->monoMaster.chainCount;
            }
            if (node) {
                const int pos = session.chainIndexForSlot(kind, ch, slot);
                if (pos >= 0 && pos < count) {
                if (isClapSlotType(sm.type.c_str())) {
                    if (clap::Instance* inst = clap::instanceOf(node[pos].state)) {
                        int i = 0;
                        for (const auto& pi : inst->params()) {
                            list.push_back({ { "index", i++ }, { "id", pi.id },
                                             { "name", pi.name.empty() ? ("P" + std::to_string(pi.id)) : pi.name },
                                             { "min", pi.min }, { "max", pi.max },
                                             { "def", pi.def }, { "flags", pi.flags },
                                             { "value", inst->getParam(pi.id) } });
                        }
                    }
                } else if (node[pos].desc) {
                    // Нативное ядро — тот же формат, что у CLAP (универсально).
                    const KernelDesc* kd = node[pos].desc;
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
        }
        json r = { { "ok", true }, { "params", list } };
        res.set_content(r.dump(), "application/json");
    });

    // GET /api/slot/meters?kind=strip&ch=0&slot=0 — метры ядра слота.
    svr->Get("/api/slot/meters", [&session](const httplib::Request& req, httplib::Response& res) {
        const std::string kind = req.has_param("kind") ? req.get_param_value("kind") : "strip";
        const int ch   = req.has_param("ch")   ? std::stoi(req.get_param_value("ch"))   : -1;
        const int slot = req.has_param("slot") ? std::stoi(req.get_param_value("slot")) : -1;

        json meters = json::array();
        if (const Plan* p = session.plan()) {
            const ChainNode* node = nullptr;
            int count = 0;
            if (kind == "strip" && ch < p->strips.size()) { node = p->strips[ch].chain; count = p->strips[ch].chainCount; }
            else if (kind == "bus" && ch < p->buses.size()) { node = p->buses[ch].chain; count = p->buses[ch].chainCount; }
            else if (kind == "aux" && ch < p->auxes.size()) { node = p->auxes[ch].chain; count = p->auxes[ch].chainCount; }
            else if (kind == "fx"  && ch < p->fx.size())    { node = p->fx[ch].chain;    count = p->fx[ch].chainCount; }
            else if (kind == "master")                    { node = p->master.chain;    count = p->master.chainCount; }
            else if (kind == "monomaster")                { node = p->monoMaster.chain; count = p->monoMaster.chainCount; }
            if (node) {
                const int pos = session.chainIndexForSlot(kind, ch, slot);
                if (pos >= 0 && pos < count) {
                    const int mn = node[pos].meterCount.load(std::memory_order_relaxed);
                    for (int m = 0; m < mn; ++m)
                        meters.push_back(node[pos].meterOut[m].load(std::memory_order_relaxed));
                }
            }
        }
        json r = { { "ok", true }, { "meters", meters } };
        res.set_header("Cache-Control", "no-store");
        res.set_content(r.dump(), "application/json");
    });

    // GET /api/slot/plots?kind&ch&slot — описания динамических графиков ядра.
    svr->Get("/api/slot/plots", [&session](const httplib::Request& req, httplib::Response& res) {
        const std::string kind = req.has_param("kind") ? req.get_param_value("kind") : "strip";
        const int ch = req.has_param("ch") ? std::stoi(req.get_param_value("ch")) : -1;
        const int slot = req.has_param("slot") ? std::stoi(req.get_param_value("slot")) : -1;
        json list = json::array();
        if (const ChainNode* nd = slotNode(session, kind, ch, slot)) {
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
    svr->Get("/api/slot/plot", [&session](const httplib::Request& req, httplib::Response& res) {
        const std::string kind = req.has_param("kind") ? req.get_param_value("kind") : "strip";
        const int ch = req.has_param("ch") ? std::stoi(req.get_param_value("ch")) : -1;
        const int slot = req.has_param("slot") ? std::stoi(req.get_param_value("slot")) : -1;
        const int index = req.has_param("index") ? std::stoi(req.get_param_value("index")) : 0;
        int points = req.has_param("points") ? std::stoi(req.get_param_value("points")) : 256;
        points = std::max(2, std::min(points, 2048));
        json data = json::array();
        if (const ChainNode* nd = slotNode(session, kind, ch, slot)) {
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
    svr->Get("/api/slot/capture", [&session](const httplib::Request& req, httplib::Response& res) {
        const std::string kind = req.has_param("kind") ? req.get_param_value("kind") : "strip";
        const int ch = req.has_param("ch") ? std::stoi(req.get_param_value("ch")) : -1;
        const int slot = req.has_param("slot") ? std::stoi(req.get_param_value("slot")) : -1;
        int maxN = req.has_param("max") ? std::stoi(req.get_param_value("max")) : 1024;
        maxN = std::max(2, std::min(maxN, 8192));
        json data = json::array();
        if (const ChainNode* nd = slotNode(session, kind, ch, slot)) {
            if (nd->desc && nd->desc->capture && nd->state) {
                std::vector<float> buf(static_cast<size_t>(maxN), 0.f);
                const int got = nd->desc->capture(nd->state, buf.data(), maxN);
                for (int i = 0; i < got; ++i) data.push_back(buf[i]);
            }
        }
        res.set_header("Cache-Control", "no-store");
        res.set_content(json{ { "ok", true }, { "data", data } }.dump(), "application/json");
    });
}

} // namespace mixg::api
