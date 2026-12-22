// MIX.G — HTTP-роуты пресетов плагинов (/api/presets/*). См. ApiPresets.h.
#include "net/ApiPresets.h"

#include "control/Session.h"
#include "plan/KernelRegistry.h"

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

using json = nlohmann::json;

namespace mixg::api {
namespace {

namespace fs = std::filesystem;

// Каталог пресетов: MIXG_PRESETS или ~/.config/mixg/presets.
std::string presetsDir() {
    if (const char* e = std::getenv("MIXG_PRESETS")) {
        if (*e) return e;
    }
    const char* xdg = std::getenv("XDG_CONFIG_HOME");
    std::string base = (xdg && *xdg) ? std::string(xdg) : (std::string(std::getenv("HOME") ? std::getenv("HOME") : ".") + "/.config");
    return base + "/mixg/presets";
}

// Безопасное имя файла: разрешаем пробелы и обычную пунктуацию (имя
// пресета = имя файла), запрещаем только разделители пути и управляющие.
std::string safeName(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' ||
            c == '"' || c == '<' || c == '>' || c == '|' || c < 0x20 || c == 0x7f)
            out.push_back('_');
        else
            out.push_back(static_cast<char>(c));
    }
    // Ведущие точки/пробелы — нежелательны (скрытые файлы, "..").
    while (!out.empty() && (out.front() == '.' || out.front() == ' ')) out.erase(out.begin());
    while (!out.empty() && out.back() == ' ') out.pop_back();
    if (out.empty() || out == "..") out = "_";
    return out;
}

// Ключ каталога для типа слота: native-тип как есть ("eq8"), CLAP —
// "clap_<pluginId>" (без пути: один и тот же плагин из одного .clap).
std::string typeKey(const std::string& slotType) {
    if (slotType.rfind("clap:", 0) == 0) {
        const auto p2 = slotType.rfind(':');
        const std::string id = (p2 != std::string::npos) ? slotType.substr(p2 + 1) : slotType.substr(5);
        return safeName(std::string("clap_") + id);
    }
    return safeName(slotType);
}

long long nowSec() {
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

} // namespace

void registerPresetRoutes(httplib::Server* svr, Session& session) {

    // GET /api/presets/list?type=eq8 → {ok, type, dir, presets:[{name, modified}]}
    svr->Get("/api/presets/list", [](const httplib::Request& req, httplib::Response& res) {
        const std::string type = req.has_param("type") ? req.get_param_value("type") : "";
        const std::string key  = typeKey(type);
        const std::string dir  = presetsDir() + "/" + key;
        json list = json::array();
        std::error_code ec;
        for (const auto& ent : fs::directory_iterator(dir, ec)) {
            if (!ent.is_regular_file()) continue;
            const std::string fn = ent.path().filename().string();
            if (fn.size() < 6 || fn.rfind(".json") != fn.size() - 5) continue;
            json it = { { "name", fn.substr(0, fn.size() - 5) } };
            // Настоящее имя пресета — из файла (имя файла санитизировано).
            {
                std::ifstream in(ent.path());
                if (in) {
                    try { json pj; in >> pj; if (pj.contains("name") && pj["name"].is_string()) it["name"] = pj["name"].get<std::string>(); } catch (...) {}
                }
            }
            if (auto t = fs::last_write_time(ent.path(), ec); !ec) {
                const auto nowFile = fs::file_time_type::clock::now();
                const auto nowSys  = std::chrono::system_clock::now();
                const auto delta   = nowSys.time_since_epoch() - nowFile.time_since_epoch();
                it["modified"] = std::chrono::duration_cast<std::chrono::seconds>(
                    t.time_since_epoch() + delta).count();
            }
            list.push_back(std::move(it));
        }
        std::sort(list.begin(), list.end(), [](const json& a, const json& b) {
            return a.value("name", "") < b.value("name", "");
        });
        json r = { { "ok", true }, { "type", type }, { "key", key }, { "dir", dir }, { "presets", list } };
        res.set_content(r.dump(), "application/json");
    });

    // POST /api/presets/save {kind, ch, slot, type?, name} — снять пресет со слота.
    svr->Post("/api/presets/save", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            const std::string kind = j.value("kind", "strip");
            const int ch   = j.value("ch", -1);
            const int idx  = j.value("slot", -1);
            const std::string name = j.value("name", "");
            if (name.empty()) {
                res.status = 400;
                res.set_content(R"({"ok":false,"error":"preset name required"})", "application/json");
                return;
            }
            auto ref = session.slotRef(kind, ch);
            if (!ref.slots || idx < 0 || idx >= ref.count->load()) {
                res.status = 400;
                res.set_content(R"({"ok":false,"error":"slot not found"})", "application/json");
                return;
            }
            const SlotModel& sm = (*ref.slots)[idx];
            if (sm.type.empty()) {
                res.status = 400;
                res.set_content(R"({"ok":false,"error":"slot is empty"})", "application/json");
                return;
            }
            const std::string type = j.value("type", sm.type);
            if (typeKey(type) != typeKey(sm.type)) {
                res.status = 400;
                res.set_content(R"({"ok":false,"error":"type mismatch"})", "application/json");
                return;
            }

            json pj = {
                { "proto", 1 },
                { "type", sm.type },
                { "key", typeKey(sm.type) },
                { "name", name },
                { "created", nowSec() },
            };
            const int nv = sm.valueCount.load();
            if (nv > 0) {
                json vals = json::array();
                for (int k = 0; k < nv; ++k)
                    vals.push_back(sm.values[k].value.load(std::memory_order_relaxed));
                pj["values"] = std::move(vals);
            }
            pj["sc"] = {
                { "enabled",  !!sm.scEnabled.load() },
                { "source",   sm.scSource.load() },
                { "domain",   sm.scDomain.load() },
                { "key_mode", sm.scKeyMode.load() },
                { "key_freq", sm.scKeyFreq.value.load() },
                { "key_q",    sm.scKeyQ.value.load() },
                { "gain_db",  sm.scGainDb.value.load() }
            };
            if (isClapSlotType(sm.type.c_str())) {
                const std::string b64 = session.pluginStateBase64(kind, ch, idx);
                if (!b64.empty()) pj["clap_state"] = b64;
            }

            const std::string dir = presetsDir() + "/" + typeKey(sm.type);
            std::error_code ec;
            fs::create_directories(dir, ec);
            const std::string path = dir + "/" + safeName(name) + ".json";
            std::ofstream out(path);
            if (!out) {
                res.status = 500;
                res.set_content(R"({"ok":false,"error":"cannot write preset file"})", "application/json");
                return;
            }
            out << pj.dump(2) << "\n";
            if (!out) {
                res.status = 500;
                res.set_content(R"({"ok":false,"error":"write failed"})", "application/json");
                return;
            }
            json r = { { "ok", true }, { "name", name }, { "path", path } };
            res.set_content(r.dump(), "application/json");
        } catch (const std::exception&) {
            res.status = 400;
            res.set_content(R"({"ok":false,"error":"bad request"})", "application/json");
        }
    });

    // POST /api/presets/load {kind, ch, slot, type?, name} — наложить пресет на слот.
    svr->Post("/api/presets/load", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            const std::string kind = j.value("kind", "strip");
            const int ch   = j.value("ch", -1);
            const int idx  = j.value("slot", -1);
            const std::string name = j.value("name", "");
            if (name.empty()) {
                res.status = 400;
                res.set_content(R"({"ok":false,"error":"preset name required"})", "application/json");
                return;
            }
            auto ref = session.slotRef(kind, ch);
            if (!ref.slots || idx < 0 || idx >= ref.count->load()) {
                res.status = 400;
                res.set_content(R"({"ok":false,"error":"slot not found"})", "application/json");
                return;
            }
            SlotModel& sm = (*ref.slots)[idx];
            if (sm.type.empty()) {
                res.status = 400;
                res.set_content(R"({"ok":false,"error":"slot is empty"})", "application/json");
                return;
            }
            const std::string type = j.value("type", sm.type);
            if (typeKey(type) != typeKey(sm.type)) {
                res.status = 400;
                res.set_content(R"({"ok":false,"error":"type mismatch"})", "application/json");
                return;
            }

            const std::string path = presetsDir() + "/" + typeKey(sm.type) + "/" + safeName(name) + ".json";
            std::ifstream in(path);
            if (!in) {
                res.status = 404;
                res.set_content(R"({"ok":false,"error":"preset not found"})", "application/json");
                return;
            }
            json pj;
            try { in >> pj; } catch (...) {
                res.status = 400;
                res.set_content(R"({"ok":false,"error":"invalid preset file"})", "application/json");
                return;
            }

            EngineModel& m = session.model();
            const KernelDesc* kd = findNativeKernel(sm.type.c_str());

            // --- Нативные параметры: пишем в модель (как /api/slot/param). ---
            if (kd && pj.contains("values") && pj["values"].is_array()) {
                const int n = std::min<int>(static_cast<int>(pj["values"].size()),
                                            std::min<int>(kd->n_params, kMaxKernelParams));
                for (int k = 0; k < n; ++k) {
                    const float v = pj["values"][k].get<float>();
                    const float c = std::clamp(v, kd->params[k].min, kd->params[k].max);
                    sm.values[k].value.store(c, std::memory_order_relaxed);
                    sm.values[k].stamp.fetch_add(1, std::memory_order_relaxed);
                }
                if (n > 0 && sm.valueCount.load() < n)
                    sm.valueCount.store(static_cast<uint8_t>(n), std::memory_order_relaxed);
            }

            // --- Сайдчейн/ключ. ---
            bool structural = false;
            if (pj.contains("sc") && pj["sc"].is_object()) {
                const auto& sc = pj["sc"];
                const int oldSource  = sm.scSource.load();
                const int oldDomain  = sm.scDomain.load();
                const int oldEnabled = sm.scEnabled.load();
                const bool enabled = sc.value("enabled", false);
                const int  source  = sc.value("source", -1);
                sm.scEnabled.store(enabled ? 1 : 0, std::memory_order_relaxed);
                sm.scSource.store(enabled ? source : -1, std::memory_order_relaxed);
                sm.scDomain.store(sc.value("domain", sm.scDomain.load()), std::memory_order_relaxed);
                sm.scKeyMode.store(static_cast<uint8_t>(std::clamp(sc.value("key_mode", 0), 0, 3)),
                                   std::memory_order_relaxed);
                sm.scKeyFreq.value.store(sc.value("key_freq", 1000.0f), std::memory_order_relaxed);
                sm.scKeyQ.value.store(sc.value("key_q", 0.7f), std::memory_order_relaxed);
                sm.scGainDb.value.store(sc.value("gain_db", 0.0f), std::memory_order_relaxed);
                structural = (sm.scSource.load() != oldSource) ||
                             (sm.scDomain.load() != oldDomain) ||
                             (sm.scEnabled.load() != oldEnabled);
            }

            if (structural) {
                m.bumpRevision();
                session.requestRecompile();
            } else {
                session.applyFastPath();
                // Настройки фильтра ключа — быстрый путь (атомики узла плана).
                if (const Plan* p = session.plan()) {
                    const ChainNode* node = nullptr;
                    int count = 0;
                    if (kind == "strip" && ch < (int)p->strips.size()) {
                        node = p->strips[ch].chain; count = p->strips[ch].chainCount;
                    } else if (kind == "bus" && ch < (int)p->buses.size()) {
                        node = p->buses[ch].chain; count = p->buses[ch].chainCount;
                    }
                    const int pos = session.chainIndexForSlot(kind, ch, idx);
                    if (node && pos >= 0 && pos < count) {
                        ChainNode& nd = const_cast<ChainNode&>(node[pos]);
                        nd.scKeyMode.store(sm.scKeyMode.load(), std::memory_order_relaxed);
                        nd.scKeyFreq.store(sm.scKeyFreq.value.load(), std::memory_order_relaxed);
                        nd.scKeyQ.store(sm.scKeyQ.value.load(), std::memory_order_relaxed);
                        nd.scGain.store(sm.scGainDb.value.load(), std::memory_order_relaxed);
                    }
                }
            }

            // --- CLAP: состояние плагина. ---
            bool clapApplied = false;
            if (isClapSlotType(sm.type.c_str()) && pj.contains("clap_state")) {
                const std::string b64 = pj.value("clap_state", "");
                if (!b64.empty()) clapApplied = session.setPluginStateBase64(kind, ch, idx, b64);
            }

            json r = { { "ok", true }, { "name", name }, { "clap_state", clapApplied } };
            res.set_content(r.dump(), "application/json");
        } catch (const std::exception&) {
            res.status = 400;
            res.set_content(R"({"ok":false,"error":"bad request"})", "application/json");
        }
    });

    // DELETE /api/presets/remove?type=&name=
    svr->Delete("/api/presets/remove", [](const httplib::Request& req, httplib::Response& res) {
        const std::string type = req.has_param("type") ? req.get_param_value("type") : "";
        const std::string name = req.has_param("name") ? req.get_param_value("name") : "";
        if (type.empty() || name.empty()) { res.status = 400; return; }
        const std::string path = presetsDir() + "/" + typeKey(type) + "/" + safeName(name) + ".json";
        std::error_code ec;
        const bool a = fs::remove(path, ec);
        if (!a) {
            res.status = 404;
            res.set_content(R"({"ok":false,"error":"no such preset"})", "application/json");
            return;
        }
        res.set_content(R"({"ok":true})", "application/json");
    });
}

} // namespace mixg::api
