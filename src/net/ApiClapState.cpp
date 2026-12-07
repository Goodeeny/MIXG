// MIX.G — HTTP-роуты CLAP-state/files слота. Вынесено из Api::start.
#include "net/ApiClapState.h"

#include "control/Session.h"
#include "clap/PluginBridge.h"

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

using json = nlohmann::json;

namespace mixg::api {
namespace {

// Живой экземпляр CLAP-плагина в слоте (или nullptr).
clap::Instance* findClapInstance(Session& session, const std::string& kind, int ch, int slot) {
    const Plan* p = session.plan();
    if (!p) return nullptr;
    const ChainNode* node = nullptr; int count = 0;
    if (kind == "strip" && ch < (int)p->strips.size()) { node = p->strips[ch].chain; count = p->strips[ch].chainCount; }
    else if (kind == "bus" && ch < (int)p->buses.size()) { node = p->buses[ch].chain; count = p->buses[ch].chainCount; }
    else if (kind == "aux" && ch < (int)p->auxes.size()) { node = p->auxes[ch].chain; count = p->auxes[ch].chainCount; }
    else if (kind == "fx" && ch < (int)p->fx.size()) { node = p->fx[ch].chain; count = p->fx[ch].chainCount; }
    else if (kind == "master") { node = p->master.chain; count = p->master.chainCount; }
    if (!node || slot < 0 || slot >= count) return nullptr;
    return clap::instanceOf(node[slot].state);
}

} // namespace

void registerClapStateRoutes(httplib::Server* svr, Session& session) {
    // GET  /api/slot/state?kind&ch&slot&key  → {ok,value}
    svr->Get("/api/slot/state", [&session](const httplib::Request& req, httplib::Response& res) {
        const std::string kind = req.has_param("kind") ? req.get_param_value("kind") : "strip";
        const int ch = req.has_param("ch") ? std::stoi(req.get_param_value("ch")) : -1;
        const int slot = req.has_param("slot") ? std::stoi(req.get_param_value("slot")) : -1;
        const std::string key = req.has_param("key") ? req.get_param_value("key") : "";
        json r = { { "ok", true }, { "value", "" } };
        if (clap::Instance* inst = findClapInstance(session, kind, ch, slot)) {
            if (!key.empty()) r["value"] = inst->getStateKey(key);
        } else {
            r["ok"] = false; r["error"] = "not a clap slot";
        }
        res.set_content(r.dump(), "application/json");
    });

    // POST /api/slot/state {kind,ch,slot,key,value} → записать ключ (AmpForge WAV/NAM).
    svr->Post("/api/slot/state", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body);
            const std::string kind = j.value("kind", "strip");
            const int ch = j.value("ch", -1);
            const int slot = j.value("slot", -1);
            const std::string key = j.value("key", "");
            const std::string value = j.value("value", "");
            clap::Instance* inst = findClapInstance(session, kind, ch, slot);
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
    // Сохраняет в ~/.local/share/mixg/uploads и возвращает серверный путь
    // (браузер не знает абсолютный путь локального файла).
    svr->Post("/api/slot/state/upload", [](const httplib::Request& req, httplib::Response& res) {
        try {
            const std::string ext = req.has_param("ext") ? req.get_param_value("ext") : ".bin";
            std::string name = req.has_param("name") ? req.get_param_value("name") : "upload";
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

    // GET /api/slot/outputs?kind&ch&slot — output-параметры CLAP (input_level, cpu, tuner).
    svr->Get("/api/slot/outputs", [&session](const httplib::Request& req, httplib::Response& res) {
        const std::string kind = req.has_param("kind") ? req.get_param_value("kind") : "strip";
        const int ch = req.has_param("ch") ? std::stoi(req.get_param_value("ch")) : -1;
        const int slot = req.has_param("slot") ? std::stoi(req.get_param_value("slot")) : -1;
        json out = json::object();
        if (clap::Instance* inst = findClapInstance(session, kind, ch, slot)) {
            for (const auto& p : inst->params()) {
                if (p.flags & (1u << 3))          // CLAP_PARAM_IS_READONLY (output)
                    out[std::to_string(p.id)] = inst->getParam(p.id);
            }
        }
        json r = { { "ok", true }, { "outputs", out } };
        res.set_header("Cache-Control", "no-store");
        res.set_content(r.dump(), "application/json");
    });
}

} // namespace mixg::api
