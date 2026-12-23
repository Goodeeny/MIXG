// MIX.G — HTTP-роуты многоканального рекордера (/api/recorder/*). См. ApiRecorder.h.
#include "net/ApiRecorder.h"

#include "control/Session.h"

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <string>
#include <vector>

using json = nlohmann::json;

namespace mixg::api {
namespace {

void sendErr(httplib::Response& res, int status, const std::string& err) {
    res.status = status;
    res.set_content(json{ { "ok", false }, { "error", err } }.dump(), "application/json");
}

// Максимальный код источника — общий с Recorder (см. Recorder.h).

// Все доступные источники записи по текущей модели: мастер L/R, каналы
// (IN / PRE / POST), сабгруппы L/R, FX L/R. AUX в запись не входит.
// Поле "group" — для UI (MASTER / CHANNELS / BUSES / FX).
json sourcesList(Session& session) {
    EngineModel& m = session.model();
    json arr = json::array();
    arr.push_back({ { "code", kRecMasterL }, { "label", "Master L" }, { "group", "MASTER" } });
    arr.push_back({ { "code", kRecMasterR }, { "label", "Master R" }, { "group", "MASTER" } });

    // Каналы: каждый (моно или стерео) даёт 3 пары кодов: IN / PRE / POST.
    // В UI это один «канал» с выбором точки (контекстное меню по долгому тапу).
    const int ns = std::min<int>(kMaxStrips, m.stripCount.load(std::memory_order_relaxed));
    for (int c = 0; c < ns; ++c) {
        const StripModel& s = m.strips[static_cast<size_t>(c)];
        if (!s.active.load(std::memory_order_relaxed)) continue;
        const std::string nm = s.name.empty() ? ("CH " + std::to_string(c + 1)) : s.name;
        const bool stereo = s.stereo.load(std::memory_order_relaxed) != 0;
        auto addPt = [&](int base, const char* pt) {
            arr.push_back({ { "code", recChL(base, c) }, { "label", nm + " L " + pt },
                            { "group", "CHANNELS" }, { "ch", c }, { "point", pt },
                            { "l", recChL(base, c) },
                            { "r", stereo ? recChR(base, c) : recChL(base, c) } });
        };
        addPt(kRecChInBase,   "IN");
        addPt(kRecChPreBase,  "PRE");
        addPt(kRecChPostBase, "POST");
    }

    const int nb = std::min<int>(kMaxBuses, m.busCount.load(std::memory_order_relaxed));
    for (int b = 0; b < nb; ++b) {
        const std::string nm = m.buses[static_cast<size_t>(b)].name.empty()
                             ? ("Bus " + std::to_string(b + 1)) : m.buses[static_cast<size_t>(b)].name;
        arr.push_back({ { "code", recBusL(b) }, { "label", nm + " L" }, { "group", "BUSES" } });
        arr.push_back({ { "code", recBusR(b) }, { "label", nm + " R" }, { "group", "BUSES" } });
    }
    const int nf = std::min<int>(kMaxFx, m.fxCount.load(std::memory_order_relaxed));
    for (int f = 0; f < nf; ++f) {
        const std::string nm = m.fx[static_cast<size_t>(f)].name.empty()
                             ? ("FX " + std::to_string(f + 1)) : m.fx[static_cast<size_t>(f)].name;
        arr.push_back({ { "code", recFxL(f) }, { "label", nm + " L" }, { "group", "FX" } });
        arr.push_back({ { "code", recFxR(f) }, { "label", nm + " R" }, { "group", "FX" } });
    }
    return arr;
}

json statusJson(Session& session) {
    Recorder& r = session.recorder();
    json srcs = json::array();
    for (const auto& s : r.sources()) {
        srcs.push_back({ { "code", s.code }, { "label", s.label } });
    }
    json flist = json::array();
    for (const auto& f : r.files()) {
        flist.push_back({ { "path", f.path }, { "name", f.name }, { "channels", f.channels } });
    }
    return {
        { "ok", true },
        { "recording", r.recording() },
        { "seconds", r.seconds() },
        { "frames", r.framesWritten() },
        { "channels", r.channels() },
        { "rate", session.model().sampleRate },
        { "file", r.fileName() },
        { "dir", r.dir() },
        { "session", r.sessionDir() },
        { "files", flist },
        { "sources", srcs },
        { "overflows", r.overflows() },
        { "error", r.lastError() }
    };
}

// Разбор массива кодов источников из JSON → RecSource (с человекочитаемыми
// подписями по текущей модели). Разрешены только источники, реально
// существующие в сессии (мастер, активные каналы, сабгруппы, FX).
std::vector<RecSource> parseSources(Session& session, const json& arr) {
    std::vector<int> codes;
    if (arr.is_array()) {
        for (const auto& v : arr) {
            if (!v.is_number_integer()) continue;
            codes.push_back(v.get<int>());
        }
    }
    return recSourcesFromCodes(session.model(), codes);
}

} // namespace

void registerRecorderRoutes(httplib::Server* svr, Session& session) {

    svr->Get("/api/recorder/status", [&session](const httplib::Request&, httplib::Response& res) {
        res.set_content(statusJson(session).dump(), "application/json");
    });

    svr->Get("/api/recorder/sources", [&session](const httplib::Request&, httplib::Response& res) {
        res.set_content(json{ { "ok", true }, { "items", sourcesList(session) } }.dump(), "application/json");
    });

    svr->Post("/api/recorder/sources", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            const auto j = json::parse(req.body.empty() ? "{}" : req.body);
            if (!j.contains("sources") || !j["sources"].is_array()) {
                sendErr(res, 400, "sources required");
                return;
            }
            Recorder& r = session.recorder();
            if (r.recording()) {
                sendErr(res, 409, "recording in progress");
                return;
            }
            r.setSources(parseSources(session, j["sources"]));
            session.recorderSyncCodes();
            res.set_content(statusJson(session).dump(), "application/json");
        } catch (const std::exception&) { sendErr(res, 400, "bad request"); }
    });

    svr->Post("/api/recorder/start", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            const auto j = json::parse(req.body.empty() ? "{}" : req.body);
            Recorder& r = session.recorder();
            if (j.contains("sources") && j["sources"].is_array()) {
                if (r.recording()) { sendErr(res, 409, "already recording"); return; }
                r.setSources(parseSources(session, j["sources"]));
            }
            // Коды источников в RT-снимок — ДО start (иначе гонка с RT).
            session.recorderSyncCodes();
            r.setSampleRate(session.model().sampleRate);
            std::string err;
            if (!r.start(err)) { sendErr(res, 400, err); return; }
            res.set_content(statusJson(session).dump(), "application/json");
        } catch (const std::exception&) { sendErr(res, 400, "bad request"); }
    });

    svr->Post("/api/recorder/stop", [&session](const httplib::Request&, httplib::Response& res) {
        session.recorder().stop();
        res.set_content(statusJson(session).dump(), "application/json");
    });

    svr->Post("/api/recorder/dir", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            const auto j = json::parse(req.body.empty() ? "{}" : req.body);
            const std::string dir = j.value("dir", "");
            if (!dir.empty()) session.recorder().setDir(dir);
            res.set_content(statusJson(session).dump(), "application/json");
        } catch (const std::exception&) { sendErr(res, 400, "bad request"); }
    });
}

} // namespace mixg::api
