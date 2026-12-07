// MIX.G — HTTP-роуты сессий. Вынесено из Api::start (см. ApiSession.h).
#include "net/ApiSession.h"

#include "control/SessionStore.h"

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <filesystem>
#include <string>

using json = nlohmann::json;

namespace mixg::api {

void registerSessionRoutes(httplib::Server* svr, Session& session) {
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
    svr->Post("/api/session/save", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            const auto j = json::parse(req.body);
            const std::string name = j.value("name", "default");
            const std::string dir  = SessionStore::defaultDir();
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            std::string err;
            SessionStore store(session);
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
    svr->Get("/api/session/layout", [&session](const httplib::Request& req, httplib::Response& res) {
        const std::string name = req.has_param("name") ? req.get_param_value("name") : "";
        if (name.empty()) { res.status = 400; return; }
        const std::string path = SessionStore::defaultDir() + "/" + name + ".json";
        std::string err;
        SessionStore store(session);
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
    svr->Post("/api/session/load", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            const auto j = json::parse(req.body);
            const std::string name = j.value("name", "");
            if (name.empty()) { res.status = 400; return; }
            const std::string path = SessionStore::defaultDir() + "/" + name + ".json";
            std::string err;
            SessionStore store(session);
            if (!store.load(path, err)) {
                res.status = 400;
                json e = { { "ok", false }, { "error", err } };
                res.set_content(e.dump(), "application/json");
                return;
            }
            res.set_content(R"({"ok":true})", "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });
}

} // namespace mixg::api
