// MIX.G — HTTP-роуты многоканального плеера (/api/player/*). См. ApiPlayer.h.
#include "net/ApiPlayer.h"

#include "control/Session.h"

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

using json = nlohmann::json;

namespace mixg::api {
namespace {

namespace fs = std::filesystem;

std::string playerDir() {
    if (const char* e = std::getenv("MIXG_PLAYER_DIR")) {
        if (*e) return e;
    }
    const char* xdg = std::getenv("XDG_CONFIG_HOME");
    std::string base = (xdg && *xdg) ? std::string(xdg)
                                     : (std::string(std::getenv("HOME") ? std::getenv("HOME") : ".") + "/.config");
    return base + "/mixg/player";
}

std::string baseName(const std::string& p) {
    const auto pos = p.find_last_of("/\\");
    return pos == std::string::npos ? p : p.substr(pos + 1);
}

std::string safeName(const std::string& s, const char* def = "file.wav") {
    std::string out;
    for (unsigned char c : s) {
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' ||
            c == '"' || c == '<' || c == '>' || c == '|' || c < 0x20 || c == 0x7f)
            out.push_back('_');
        else
            out.push_back(static_cast<char>(c));
    }
    while (!out.empty() && (out.front() == '.' || out.front() == ' ')) out.erase(out.begin());
    if (out.empty()) out = def;
    return out;
}

json statusJson(Player& pl) {
    const bool loaded = pl.channels() > 0 && pl.frames() > 0;
    return json{
        { "ok", true },
        { "loaded", loaded },
        { "playing", pl.playing() },
        { "loop", pl.loop() },
        { "position", pl.position() },
        { "frames", pl.frames() },
        { "rate", pl.rate() },
        { "engineRate", pl.engineRate() },
        { "channels", pl.channels() },
        { "name", pl.name() },
        { "base", kPlayerInBase },
        // Потоковое декодирование: сколько кадров уже в кольце, дочитан ли файл,
        // какой трек следующий (очередь плейлиста).
        { "decoded", pl.decodedFrames() },
        { "streamDone", pl.streamDone() },
        { "next", pl.nextName() },
        { "nextIndex", pl.nextIndex() },
        { "currentIndex", pl.currentIndex() },
    };
}

void sendErr(httplib::Response& res, int status, const std::string& err) {
    res.status = status;
    res.set_content(json{ { "ok", false }, { "error", err } }.dump(), "application/json");
}

// --- Плейлисты ---
std::string playlistsDir() {
    if (const char* e = std::getenv("MIXG_PLAYLISTS")) {
        if (*e) return e;
    }
    const char* xdg = std::getenv("XDG_CONFIG_HOME");
    std::string base = (xdg && *xdg) ? std::string(xdg)
                                     : (std::string(std::getenv("HOME") ? std::getenv("HOME") : ".") + "/.config");
    return base + "/mixg/playlists";
}
std::string currentPlaylistFile() {
    // Файл лежит рядом с каталогом плейлистов (в базовом каталоге config).
    std::string d = playlistsDir();
    const auto pos = d.find_last_of('/');
    return (pos == std::string::npos ? d : d.substr(0, pos)) + "/player_current_playlist";
}
std::string playlistPath(const std::string& name) {
    return playlistsDir() + "/" + safeName(name) + ".json";
}
bool readPlaylist(const std::string& name, json& out) {
    std::ifstream in(playlistPath(name));
    if (!in) return false;
    try { in >> out; return out.is_object(); } catch (const std::exception&) { return false; }
}
bool writePlaylist(const std::string& name, const json& j) {
    std::error_code ec;
    fs::create_directories(playlistsDir(), ec);
    std::ofstream out(playlistPath(name));
    if (!out) return false;
    out << j.dump(2) << "\n";
    return static_cast<bool>(out);
}
std::string currentPlaylist() {
    std::ifstream in(currentPlaylistFile());
    std::string s;
    if (in && std::getline(in, s)) {
        while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ')) s.pop_back();
        while (!s.empty() && (s.front() == ' ')) s.erase(s.begin());
        if (!s.empty()) s = safeName(s);
    }
    return s;
}
void setCurrentPlaylist(const std::string& name) {
    std::ofstream out(currentPlaylistFile());
    if (out) out << name << "\n";
}
json playlistSummary(const std::string& name) {
    json pj;
    int count = 0;
    if (readPlaylist(name, pj) && pj.contains("tracks") && pj["tracks"].is_array())
        count = static_cast<int>(pj["tracks"].size());
    return json{ { "name", name }, { "count", count } };
}

} // namespace

void registerPlayerRoutes(httplib::Server* svr, Session& session) {

    // GET /api/player/status
    svr->Get("/api/player/status", [&session](const httplib::Request&, httplib::Response& res) {
        res.set_content(statusJson(session.player()).dump(), "application/json");
    });

    // GET /api/player/waveform → пики формы волны текущего файла.
    svr->Get("/api/player/waveform", [&session](const httplib::Request&, httplib::Response& res) {
        Player& pl = session.player();
        const int ch = pl.channels();
        json peaks = json::array();
        const auto wf = pl.waveform();
        for (int c = 0; c < ch && c < static_cast<int>(wf.size()); ++c) {
            json row = json::array();
            for (float v : wf[static_cast<size_t>(c)]) row.push_back(json(std::round(v * 1000.0f) / 1000.0f));
            peaks.push_back(std::move(row));
        }
        json r = { { "ok", true }, { "bins", pl.waveformBins() }, { "channels", ch },
                   { "frames", pl.frames() }, { "rate", pl.rate() }, { "peaks", peaks } };
        res.set_content(r.dump(), "application/json");
    });

    // POST /api/player/load_from_playlist {"name": "...", "index": 0} — выбрать трек.
    svr->Post("/api/player/load_from_playlist", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            const auto j = json::parse(req.body.empty() ? "{}" : req.body);
            const std::string name = j.value("name", currentPlaylist());
            const int idx = j.value("index", -1);
            json pj;
            if (name.empty() || !readPlaylist(name, pj)) { sendErr(res, 404, "плейлист не найден"); return; }
            if (!pj.contains("tracks") || !pj["tracks"].is_array() || idx < 0 ||
                idx >= static_cast<int>(pj["tracks"].size())) { sendErr(res, 400, "нет трека с таким индексом"); return; }
            const std::string path = pj["tracks"][static_cast<size_t>(idx)].value("path", "");
            if (path.empty()) { sendErr(res, 400, "у трека нет пути"); return; }
            std::string err;
            if (!session.player().load(path, err)) { sendErr(res, 400, err); return; }
            session.player().setCurrentIndex(idx);
            // Очередь: треки плейлиста после выбранного декодируются в то же
            // кольцо по мере доигрывания — бесшовные переключения без пауз.
            std::vector<Player::QueuedTrack> q;
            const int n = static_cast<int>(pj["tracks"].size());
            for (int k = idx + 1; k < n; ++k) {
                const std::string np = pj["tracks"][static_cast<size_t>(k)].value("path", "");
                if (!np.empty()) q.push_back(Player::QueuedTrack{np, k});
            }
            session.player().setQueue(std::move(q));
            res.set_content(statusJson(session.player()).dump(), "application/json");
        } catch (const std::exception&) { sendErr(res, 400, "bad request"); }
    });

    // POST /api/player/load — multipart (file) или JSON {"path": ...}.
    svr->Post("/api/player/load", [&session](const httplib::Request& req, httplib::Response& res) {
        Player& pl = session.player();
        std::string path, err;
        if (req.is_multipart_form_data()) {
            if (!req.form.has_file("file")) { sendErr(res, 400, "нет файла (поле file)"); return; }
            const auto fd = req.form.get_file("file");
            if (fd.content.empty()) { sendErr(res, 400, "пустой файл"); return; }
            std::error_code ec;
            fs::create_directories(playerDir(), ec);
            path = playerDir() + "/" + safeName(fd.filename.empty() ? "file" : fd.filename);
            std::ofstream out(path, std::ios::binary | std::ios::trunc);
            out.write(fd.content.data(), static_cast<std::streamsize>(fd.content.size()));
            if (!out) { sendErr(res, 500, "не удалось сохранить файл"); return; }
            if (!pl.load(path, err)) { sendErr(res, 400, err); return; }
        } else {
            try {
                const auto j = json::parse(req.body.empty() ? "{}" : req.body);
                path = j.value("path", "");
            } catch (const std::exception&) { sendErr(res, 400, "bad request"); return; }
            if (path.empty()) { sendErr(res, 400, "path required"); return; }
            if (!pl.load(path, err)) { sendErr(res, 400, err); return; }
        }
        res.set_content(statusJson(pl).dump(), "application/json");
    });

    // POST /api/player/unload — освободить файл.
    svr->Post("/api/player/unload", [&session](const httplib::Request&, httplib::Response& res) {
        session.player().unload();
        res.set_content(statusJson(session.player()).dump(), "application/json");
    });

    svr->Post("/api/player/play", [&session](const httplib::Request&, httplib::Response& res) {
        Player& pl = session.player();
        if (pl.channels() <= 0) { sendErr(res, 400, "файл не загружен"); return; }
        // Конец файла — старт с начала (обычное поведение транспорта).
        if (!pl.loop() && pl.position() >= pl.frames()) pl.seek(0);
        pl.play();
        res.set_content(statusJson(pl).dump(), "application/json");
    });

    svr->Post("/api/player/pause", [&session](const httplib::Request&, httplib::Response& res) {
        session.player().pause();
        res.set_content(statusJson(session.player()).dump(), "application/json");
    });

    svr->Post("/api/player/stop", [&session](const httplib::Request&, httplib::Response& res) {
        session.player().stop();
        res.set_content(statusJson(session.player()).dump(), "application/json");
    });

    // POST /api/player/seek {"frame": N} (или {"pos": секунды}).
    svr->Post("/api/player/seek", [&session](const httplib::Request& req, httplib::Response& res) {
        Player& pl = session.player();
        int frame = 0;
        try {
            const auto j = json::parse(req.body.empty() ? "{}" : req.body);
            if (j.contains("pos")) frame = static_cast<int>(j.value("pos", 0.0) * pl.rate());
            else frame = j.value("frame", 0);
        } catch (const std::exception&) { sendErr(res, 400, "bad request"); return; }
        if (frame < 0) frame = 0;
        if (pl.frames() > 0 && frame > pl.frames()) frame = pl.frames();
        pl.seek(frame);
        res.set_content(statusJson(pl).dump(), "application/json");
    });

    // POST /api/player/loop {"on": true}
    svr->Post("/api/player/loop", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            const auto j = json::parse(req.body.empty() ? "{}" : req.body);
            session.player().setLoop(j.value("on", false));
        } catch (const std::exception&) { sendErr(res, 400, "bad request"); return; }
        res.set_content(statusJson(session.player()).dump(), "application/json");
    });

    // ---------------- Плейлисты ----------------

    // GET /api/playlist/list → {ok, current, items:[{name, count}]}
    svr->Get("/api/playlist/list", [](const httplib::Request&, httplib::Response& res) {
        json items = json::array();
        std::error_code ec;
        for (const auto& ent : fs::directory_iterator(playlistsDir(), ec)) {
            if (!ent.is_regular_file() || ent.path().extension() != ".json") continue;
            const std::string name = ent.path().stem().string();
            items.push_back(playlistSummary(name));
        }
        std::sort(items.begin(), items.end(), [](const json& a, const json& b) {
            return a.value("name", "") < b.value("name", "");
        });
        json r = { { "ok", true }, { "current", currentPlaylist() }, { "items", items } };
        res.set_content(r.dump(), "application/json");
    });

    // POST /api/playlist/create {name}
    svr->Post("/api/playlist/create", [](const httplib::Request& req, httplib::Response& res) {
        try {
            const auto j = json::parse(req.body.empty() ? "{}" : req.body);
            const std::string raw = j.value("name", "");
            if (raw.empty()) { sendErr(res, 400, "нужно имя плейлиста"); return; }
            const std::string name = safeName(raw, "");
            if (name.empty()) { sendErr(res, 400, "нужно имя плейлиста"); return; }
            json pj = { { "name", raw }, { "tracks", json::array() } };
            if (!writePlaylist(name, pj)) { sendErr(res, 500, "не удалось записать плейлист"); return; }
            // Если это первый плейлист — делаем его текущим.
            if (currentPlaylist().empty()) setCurrentPlaylist(name);
            res.set_content(json{ { "ok", true }, { "name", raw }, { "current", currentPlaylist() } }.dump(), "application/json");
        } catch (const std::exception&) { sendErr(res, 400, "bad request"); }
    });

    // POST /api/playlist/select {name}
    svr->Post("/api/playlist/select", [](const httplib::Request& req, httplib::Response& res) {
        try {
            const auto j = json::parse(req.body.empty() ? "{}" : req.body);
            const std::string name = safeName(j.value("name", ""), "");
            json pj;
            if (name.empty() || !readPlaylist(name, pj)) { sendErr(res, 404, "плейлист не найден"); return; }
            setCurrentPlaylist(name);
            res.set_content(json{ { "ok", true }, { "current", name } }.dump(), "application/json");
        } catch (const std::exception&) { sendErr(res, 400, "bad request"); }
    });

    // POST /api/playlist/rename {from, to}
    svr->Post("/api/playlist/rename", [](const httplib::Request& req, httplib::Response& res) {
        try {
            const auto j = json::parse(req.body.empty() ? "{}" : req.body);
            const std::string from = safeName(j.value("from", ""), "");
            const std::string toRaw = j.value("to", "");
            const std::string to = safeName(toRaw, "");
            json pj;
            if (from.empty() || to.empty() || !readPlaylist(from, pj)) { sendErr(res, 404, "плейлист не найден"); return; }
            pj["name"] = toRaw;
            if (!writePlaylist(to, pj)) { sendErr(res, 500, "не удалось записать плейлист"); return; }
            if (from != to) {
                std::error_code ec;
                fs::remove(playlistPath(from), ec);
                if (currentPlaylist() == from) setCurrentPlaylist(to);
            }
            res.set_content(json{ { "ok", true }, { "name", toRaw }, { "current", currentPlaylist() } }.dump(), "application/json");
        } catch (const std::exception&) { sendErr(res, 400, "bad request"); }
    });

    // DELETE /api/playlist/remove?name=
    svr->Delete("/api/playlist/remove", [](const httplib::Request& req, httplib::Response& res) {
        const std::string name = req.has_param("name") ? safeName(req.get_param_value("name"), "") : "";
        if (name.empty()) { sendErr(res, 400, "нужно имя"); return; }
        std::error_code ec;
        if (!fs::remove(playlistPath(name), ec) || ec) { sendErr(res, 404, "плейлист не найден"); return; }
        if (currentPlaylist() == name) setCurrentPlaylist("");
        res.set_content(json{ { "ok", true }, { "current", currentPlaylist() } }.dump(), "application/json");
    });

    // GET /api/playlist/get?name= → {ok, name, tracks:[{path, title, exists}]}
    svr->Get("/api/playlist/get", [](const httplib::Request& req, httplib::Response& res) {
        const std::string name = safeName(req.has_param("name") ? req.get_param_value("name") : currentPlaylist(), "");
        json pj;
        if (name.empty() || !readPlaylist(name, pj)) { sendErr(res, 404, "плейлист не найден"); return; }
        json tracks = json::array();
        for (const auto& t : pj.value("tracks", json::array())) {
            const std::string path = t.value("path", "");
            std::error_code ec;
            tracks.push_back({ { "path", path },
                               { "title", t.value("title", baseName(path)) },
                               { "exists", fs::exists(path, ec) } });
        }
        res.set_content(json{ { "ok", true }, { "name", pj.value("name", name) }, { "tracks", tracks } }.dump(),
                        "application/json");
    });

    // POST /api/playlist/add {name?, path, title?}
    svr->Post("/api/playlist/add", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            const auto j = json::parse(req.body.empty() ? "{}" : req.body);
            const std::string name = safeName(j.contains("name") ? j.value("name", "") : currentPlaylist(), "");
            const std::string path = j.value("path", "");
            if (name.empty()) { sendErr(res, 400, "не выбран плейлист"); return; }
            if (path.empty()) { sendErr(res, 400, "нужен путь к файлу"); return; }
            std::string err;
            if (!session.player().load(path, err)) { sendErr(res, 400, err); return; }
            json pj;
            if (!readPlaylist(name, pj)) pj = { { "name", name }, { "tracks", json::array() } };
            json& tr = pj["tracks"];
            if (!tr.is_array()) tr = json::array();
            tr.push_back({ { "path", path }, { "title", j.value("title", baseName(path)) } });
            if (!writePlaylist(name, pj)) { sendErr(res, 500, "не удалось записать плейлист"); return; }
            json r = { { "ok", true }, { "status", statusJson(session.player()) } };
            res.set_content(r.dump(), "application/json");
        } catch (const std::exception&) { sendErr(res, 400, "bad request"); }
    });

    // POST /api/playlist/remove_track {name?, index}
    svr->Post("/api/playlist/remove_track", [](const httplib::Request& req, httplib::Response& res) {
        try {
            const auto j = json::parse(req.body.empty() ? "{}" : req.body);
            const std::string name = safeName(j.contains("name") ? j.value("name", "") : currentPlaylist(), "");
            const int idx = j.value("index", -1);
            json pj;
            if (!readPlaylist(name, pj)) { sendErr(res, 404, "плейлист не найден"); return; }
            auto& tr = pj["tracks"];
            if (!tr.is_array() || idx < 0 || idx >= static_cast<int>(tr.size())) { sendErr(res, 400, "нет трека"); return; }
            tr.erase(tr.begin() + idx);
            if (!writePlaylist(name, pj)) { sendErr(res, 500, "не удалось записать плейлист"); return; }
            res.set_content(json{ { "ok", true } }.dump(), "application/json");
        } catch (const std::exception&) { sendErr(res, 400, "bad request"); }
    });

    // POST /api/playlist/move_track {name?, from, to}
    svr->Post("/api/playlist/move_track", [](const httplib::Request& req, httplib::Response& res) {
        try {
            const auto j = json::parse(req.body.empty() ? "{}" : req.body);
            const std::string name = safeName(j.contains("name") ? j.value("name", "") : currentPlaylist(), "");
            const int from = j.value("from", -1), to = j.value("to", -1);
            json pj;
            if (!readPlaylist(name, pj)) { sendErr(res, 404, "плейлист не найден"); return; }
            auto& tr = pj["tracks"];
            const int n = tr.is_array() ? static_cast<int>(tr.size()) : 0;
            if (from < 0 || to < 0 || from >= n || to >= n) { sendErr(res, 400, "неверные индексы"); return; }
            json item = tr[from];
            tr.erase(tr.begin() + from);
            tr.insert(tr.begin() + to, item);
            if (!writePlaylist(name, pj)) { sendErr(res, 500, "не удалось записать плейлист"); return; }
            res.set_content(json{ { "ok", true } }.dump(), "application/json");
        } catch (const std::exception&) { sendErr(res, 400, "bad request"); }
    });
}

} // namespace mixg::api
