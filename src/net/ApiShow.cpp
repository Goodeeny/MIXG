// MIX.G — HTTP-роуты шоу/сцен (/api/show/*, /api/show/scene/*). См. ApiShow.h.
//
// Раскладка на диске:
//   ~/.config/mixg/shows/<show>/show.json          { name, notes, activeScene, modified }
//   ~/.config/mixg/shows/<show>/scenes/<scene>.json  снимок SessionStore (звук + ui_layout)
//   ~/.config/mixg/current_show                      имя текущего шоу (одна строка)
// Каталог шоу: MIXG_SHOWS или ~/.config/mixg/shows.
#include "net/ApiShow.h"

#include "control/SessionStore.h"

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using json = nlohmann::json;

namespace mixg::api {
namespace {

namespace fs = std::filesystem;

const char* kDefaultShow = "default";

std::string configBase() {
    const char* xdg = std::getenv("XDG_CONFIG_HOME");
    std::string base = (xdg && *xdg) ? std::string(xdg)
                                     : (std::string(std::getenv("HOME") ? std::getenv("HOME") : ".") + "/.config");
    return base + "/mixg";
}

std::string showsDir() {
    if (const char* e = std::getenv("MIXG_SHOWS")) {
        if (*e) return e;
    }
    return configBase() + "/shows";
}

std::string currentShowFile() { return configBase() + "/current_show"; }

// То же ограничение, что у пресетов: пробелы и обычная пунктуация можно,
// разделители пути/управляющие — нельзя; ведущие точки отбрасываем.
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
    while (!out.empty() && (out.front() == '.' || out.front() == ' ')) out.erase(out.begin());
    while (!out.empty() && out.back() == ' ') out.pop_back();
    if (out.empty() || out == "..") out = "_";
    return out;
}

long long nowSec() {
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

long long mtimeSec(const fs::path& p) {
    std::error_code ec;
    auto t = fs::last_write_time(p, ec);
    if (ec) return 0;
    const auto nowFile = fs::file_time_type::clock::now();
    const auto nowSys  = std::chrono::system_clock::now();
    const auto delta   = nowSys.time_since_epoch() - nowFile.time_since_epoch();
    return std::chrono::duration_cast<std::chrono::seconds>(t.time_since_epoch() + delta).count();
}

fs::path showDir(const std::string& name) { return fs::path(showsDir()) / safeName(name); }
fs::path scenesDir(const std::string& name) { return showDir(name) / "scenes"; }
fs::path scenePath(const std::string& show, const std::string& scene) {
    return scenesDir(show) / (safeName(scene) + ".json");
}

bool readJson(const fs::path& p, json& out) {
    std::ifstream in(p);
    if (!in) return false;
    try { in >> out; return true; } catch (const std::exception&) { return false; }
}

bool writeJson(const fs::path& p, const json& j) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream out(p);
    if (!out) return false;
    out << j.dump(2) << "\n";
    return static_cast<bool>(out);
}

// Метаданные шоу из show.json (или дефолт, если файла ещё нет).
json showMeta(const std::string& name) {
    json meta = { { "name", name }, { "notes", "" }, { "activeScene", "" } };
    json j;
    if (readJson(showDir(name) / "show.json", j) && j.is_object()) {
        if (j.contains("notes") && j["notes"].is_string()) meta["notes"] = j["notes"];
        if (j.contains("activeScene") && j["activeScene"].is_string()) meta["activeScene"] = j["activeScene"];
    }
    meta["modified"] = mtimeSec(showDir(name));
    return meta;
}

// Список сцен шоу: [{name, modified}], отсортирован по имени.
json sceneList(const std::string& show) {
    json arr = json::array();
    std::error_code ec;
    for (const auto& ent : fs::directory_iterator(scenesDir(show), ec)) {
        if (!ent.is_regular_file() || ent.path().extension() != ".json") continue;
        json it = { { "name", ent.path().stem().string() }, { "modified", mtimeSec(ent.path()) } };
        arr.push_back(std::move(it));
    }
    std::sort(arr.begin(), arr.end(), [](const json& a, const json& b) {
        return a.value("name", "") < b.value("name", "");
    });
    return arr;
}

bool showExists(const std::string& name) {
    std::error_code ec;
    return fs::is_directory(showDir(name), ec);
}

void ensureShow(const std::string& name) {
    std::error_code ec;
    fs::create_directories(scenesDir(name), ec);
    if (!fs::exists(showDir(name) / "show.json", ec)) {
        writeJson(showDir(name) / "show.json",
                  json{ { "name", name }, { "notes", "" }, { "activeScene", "" }, { "modified", nowSec() } });
    }
}

std::string currentShow() {
    std::ifstream in(currentShowFile());
    std::string s;
    if (in && std::getline(in, s)) {
        while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ')) s.pop_back();
        s = safeName(s);
    }
    if (s.empty()) s = kDefaultShow;
    return s;
}

void setCurrentShow(const std::string& name) {
    std::ofstream out(currentShowFile());
    if (out) out << name << "\n";
}

// Имя шоу из тела запроса или текущее.
std::string showParam(const json& body, const std::string& fallback) {
    if (body.is_object() && body.contains("show") && body["show"].is_string()) {
        const std::string s = body["show"].get<std::string>();
        if (!s.empty()) return safeName(s);
    }
    return fallback;
}

std::string showParamReq(const httplib::Request& req, const std::string& fallback) {
    if (req.has_param("show")) {
        const std::string s = req.get_param_value("show");
        if (!s.empty()) return safeName(s);
    }
    return fallback;
}

void sendJson(httplib::Response& res, const json& j, int status = 200) {
    res.status = status;
    res.set_content(j.dump(), "application/json");
}

void sendErr(httplib::Response& res, int status, const std::string& err) {
    sendJson(res, json{ { "ok", false }, { "error", err } }, status);
}

} // namespace

void registerShowRoutes(httplib::Server* svr, Session& session) {

    // GET /api/show/list → {ok, current, shows:[{name, notes, activeScene, modified, scenes:[{name,modified}]}]}
    svr->Get("/api/show/list", [](const httplib::Request&, httplib::Response& res) {
        const std::string cur = currentShow();
        json shows = json::array();
        std::error_code ec;
        for (const auto& ent : fs::directory_iterator(showsDir(), ec)) {
            if (!ent.is_directory()) continue;
            const std::string name = ent.path().filename().string();
            json meta = showMeta(name);
            meta["scenes"] = sceneList(name);
            shows.push_back(std::move(meta));
        }
        std::sort(shows.begin(), shows.end(), [](const json& a, const json& b) {
            return a.value("name", "") < b.value("name", "");
        });
        sendJson(res, json{ { "ok", true }, { "current", cur }, { "shows", shows } });
    });

    // POST /api/show/create {name} — создать шоу (no-op, если уже есть).
    svr->Post("/api/show/create", [](const httplib::Request& req, httplib::Response& res) {
        try {
            const auto j = json::parse(req.body);
            const std::string raw = j.value("name", "");
            if (raw.empty()) return sendErr(res, 400, "show name required");
            const std::string name = safeName(raw);
            ensureShow(name);
            sendJson(res, json{ { "ok", true }, { "name", name }, { "current", currentShow() } });
        } catch (const std::exception&) { sendErr(res, 400, "bad request"); }
    });

    // POST /api/show/select {name} — сделать шоу текущим.
    svr->Post("/api/show/select", [](const httplib::Request& req, httplib::Response& res) {
        try {
            const auto j = json::parse(req.body);
            const std::string name = safeName(j.value("name", ""));
            if (name.empty() || !showExists(name)) return sendErr(res, 404, "show not found");
            setCurrentShow(name);
            json meta = showMeta(name);
            meta["scenes"] = sceneList(name);
            sendJson(res, json{ { "ok", true }, { "current", name }, { "show", meta } });
        } catch (const std::exception&) { sendErr(res, 400, "bad request"); }
    });

    // POST /api/show/rename {from, to} — переименовать папку (шоу).
    svr->Post("/api/show/rename", [](const httplib::Request& req, httplib::Response& res) {
        try {
            const auto j = json::parse(req.body);
            const std::string from = safeName(j.value("from", ""));
            const std::string to   = safeName(j.value("to", ""));
            if (from.empty() || to.empty()) return sendErr(res, 400, "from/to required");
            if (!showExists(from)) return sendErr(res, 404, "folder not found");
            if (from == to) return sendJson(res, json{ { "ok", true }, { "name", to } });
            if (showExists(to)) return sendErr(res, 409, "folder already exists");
            std::error_code ec;
            fs::rename(showDir(from), showDir(to), ec);
            if (ec) return sendErr(res, 400, "rename failed: " + ec.message());
            if (currentShow() == from) setCurrentShow(to);
            // В show.json внутри — тоже новое имя.
            json meta = showMeta(to);
            meta["name"] = to;
            writeJson(showDir(to) / "show.json", meta);
            sendJson(res, json{ { "ok", true }, { "name", to }, { "current", currentShow() } });
        } catch (const std::exception&) { sendErr(res, 400, "bad request"); }
    });

    // DELETE /api/show/remove?name= — удалить шоу целиком (текущее сбрас. на default).
    svr->Delete("/api/show/remove", [](const httplib::Request& req, httplib::Response& res) {
        const std::string name = req.has_param("name") ? safeName(req.get_param_value("name")) : "";
        if (name.empty()) return sendErr(res, 400, "name required");
        if (!showExists(name)) return sendErr(res, 404, "show not found");
        std::error_code ec;
        fs::remove_all(showDir(name), ec);
        if (ec) return sendErr(res, 500, "remove failed: " + ec.message());
        if (currentShow() == name) setCurrentShow(kDefaultShow);
        sendJson(res, json{ { "ok", true }, { "current", currentShow() } });
    });

    // GET /api/show/scene/list?show= → {ok, show, current(scene), scenes:[{name,modified}]}
    svr->Get("/api/show/scene/list", [](const httplib::Request& req, httplib::Response& res) {
        const std::string show = showParamReq(req, currentShow());
        if (!showExists(show)) return sendErr(res, 404, "show not found");
        const json meta = showMeta(show);
        sendJson(res, json{ { "ok", true }, { "show", show },
                            { "current", meta.value("activeScene", "") },
                            { "scenes", sceneList(show) } });
    });

    // POST /api/show/scene/save {show?, name, layout?} — снять сцену текущего микса.
    svr->Post("/api/show/scene/save", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            const auto j = json::parse(req.body);
            const std::string raw = j.value("name", "");
            if (raw.empty()) return sendErr(res, 400, "scene name required");
            const std::string name = safeName(raw);
            const std::string show = showParam(j, currentShow());
            if (!showExists(show)) return sendErr(res, 404, "show not found");
            ensureShow(show);
            std::string err;
            SessionStore store(session);
            const std::string path = scenePath(show, name).string();
            if (!store.save(path, err, j.contains("layout") ? &j["layout"] : nullptr))
                return sendErr(res, 400, err);
            // activeScene = последняя сохранённая/загруженная сцена шоу.
            json meta = showMeta(show);
            meta["activeScene"] = name;
            meta["modified"] = nowSec();
            writeJson(showDir(show) / "show.json", meta);
            sendJson(res, json{ { "ok", true }, { "show", show }, { "name", name }, { "path", path } });
        } catch (const std::exception&) { sendErr(res, 400, "bad request"); }
    });

    // POST /api/show/scene/recall {show?, name} — загрузить сцену в движок.
    svr->Post("/api/show/scene/recall", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            const auto j = json::parse(req.body);
            const std::string raw = j.value("name", "");
            if (raw.empty()) return sendErr(res, 400, "scene name required");
            const std::string name = safeName(raw);
            const std::string show = showParam(j, currentShow());
            const std::string path = scenePath(show, name).string();
            if (!fs::exists(scenePath(show, name))) return sendErr(res, 404, "scene not found");
            std::string err;
            SessionStore store(session);
            if (!store.load(path, err)) return sendErr(res, 400, err);
            json meta = showMeta(show);
            meta["activeScene"] = name;
            meta["modified"] = nowSec();
            writeJson(showDir(show) / "show.json", meta);
            // Раскладка UI (если в сцене есть) — отдаём сразу, не заставляя
            // UI делать второй запрос.
            json layoutOut, layoutDoc;
            if (store.readLayout(path, layoutOut, err)) layoutDoc = layoutOut;
            json r = { { "ok", true }, { "show", show }, { "name", name } };
            if (!layoutDoc.is_null()) r["layout"] = layoutDoc;
            sendJson(res, r);
        } catch (const std::exception&) { sendErr(res, 400, "bad request"); }
    });

    // POST /api/show/scene/rename {show?, from, to}
    svr->Post("/api/show/scene/rename", [](const httplib::Request& req, httplib::Response& res) {
        try {
            const auto j = json::parse(req.body);
            const std::string from = safeName(j.value("from", ""));
            const std::string to   = safeName(j.value("to", ""));
            if (from.empty() || to.empty()) return sendErr(res, 400, "from/to required");
            const std::string show = showParam(j, currentShow());
            const fs::path a = scenePath(show, from), b = scenePath(show, to);
            std::error_code ec;
            if (!fs::exists(a, ec)) return sendErr(res, 404, "scene not found");
            fs::rename(a, b, ec);
            if (ec) return sendErr(res, 400, "rename failed: " + ec.message());
            json meta = showMeta(show);
            if (meta.value("activeScene", "") == from) {
                meta["activeScene"] = to;
                writeJson(showDir(show) / "show.json", meta);
            }
            sendJson(res, json{ { "ok", true }, { "show", show }, { "from", from }, { "to", to } });
        } catch (const std::exception&) { sendErr(res, 400, "bad request"); }
    });

    // DELETE /api/show/scene/remove?show=&name=
    svr->Delete("/api/show/scene/remove", [](const httplib::Request& req, httplib::Response& res) {
        const std::string name = req.has_param("name") ? safeName(req.get_param_value("name")) : "";
        if (name.empty()) return sendErr(res, 400, "name required");
        const std::string show = showParamReq(req, currentShow());
        const fs::path p = scenePath(show, name);
        std::error_code ec;
        const bool ok = fs::remove(p, ec);
        if (!ok || ec) return sendErr(res, 404, "scene not found");
        std::string ignored;
        fs::remove(p.string() + ".bak", ec);
        json meta = showMeta(show);
        if (meta.value("activeScene", "") == name) {
            meta["activeScene"] = "";
            writeJson(showDir(show) / "show.json", meta);
        }
        sendJson(res, json{ { "ok", true } });
    });
}

} // namespace mixg::api
