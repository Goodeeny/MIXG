// MIX.G — HTTP-роуты многоканального плеера (/api/player/*). См. ApiPlayer.h.
#include "net/ApiPlayer.h"

#include "control/Session.h"

#include <httplib.h>
#include <nlohmann/json.hpp>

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

std::string safeName(const std::string& s) {
    std::string out;
    for (unsigned char c : s) {
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' ||
            c == '"' || c == '<' || c == '>' || c == '|' || c < 0x20 || c == 0x7f)
            out.push_back('_');
        else
            out.push_back(static_cast<char>(c));
    }
    while (!out.empty() && (out.front() == '.' || out.front() == ' ')) out.erase(out.begin());
    if (out.empty()) out = "file.wav";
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
    };
}

void sendErr(httplib::Response& res, int status, const std::string& err) {
    res.status = status;
    res.set_content(json{ { "ok", false }, { "error", err } }.dump(), "application/json");
}

} // namespace

void registerPlayerRoutes(httplib::Server* svr, Session& session) {

    // GET /api/player/status
    svr->Get("/api/player/status", [&session](const httplib::Request&, httplib::Response& res) {
        res.set_content(statusJson(session.player()).dump(), "application/json");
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
}

} // namespace mixg::api
