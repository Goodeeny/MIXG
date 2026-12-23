// MIX.G — HTTP-роуты многоканального плеера (/api/player/*). См. ApiPlayer.h.
#include "net/ApiPlayer.h"

#include "control/Session.h"

#include <httplib.h>
#include <nlohmann/json.hpp>
#include <sndfile.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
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

// Микшер каналов файла (громкость/Mute/Solo) — [ch:{ch,gain,mute,solo}].
json channelMixJson(Player& pl) {
    json arr = json::array();
    const int n = std::max(pl.channels(), 0);
    for (int c = 0; c < n && c < kPlayerMaxChannels; ++c) {
        arr.push_back({ { "ch", c }, { "gain", pl.channelGain(c) },
                        { "mute", pl.channelMute(c) }, { "solo", pl.channelSolo(c) } });
    }
    return arr;
}

json statusJson(Player& pl) {
    std::string currentPlaylist();
    std::string loadedPlaylistName();
    bool hasPlaylistTracks(const std::string& name);
    const bool loaded = pl.channels() > 0 && pl.frames() > 0;
    const std::string curPl = currentPlaylist();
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
        // Режим «плейлист в памяти».
        { "playlist", pl.inPlaylistMode() },
        { "tracks", pl.playlistCount() },
        { "tracksReady", pl.playlistReadyCount() },
        { "waiting", pl.waitingForTrack() },
        // Потоковое декодирование: сколько кадров уже в кольце, дочитан ли файл,
        // какой трек следующий (очередь плейлиста).
        { "decoded", pl.decodedFrames() },
        { "streamDone", pl.streamDone() },
        { "next", pl.nextName() },
        { "nextIndex", pl.nextIndex() },
        { "currentIndex", pl.currentIndex() },
        // Кнопка PLAY мастера: есть ли чем играть (трек в плейлисте или
        // загруженный файл) и имя текущего трека/плейлиста для subtop.
        { "canPlay", pl.channels() > 0 || (pl.inPlaylistMode() ? pl.playlistCount() > 0
                                                         : (!curPl.empty() && hasPlaylistTracks(curPl))) },
        { "playlistName", pl.inPlaylistMode() ? loadedPlaylistName() : curPl },
        { "mix", channelMixJson(pl) },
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

// ---- Патчинг канала файла → канал микшера (сохраняется индивидуально для трека) ----
// Текущее состояние: для каждого канала файла k (0..ch-1) — какой strip
// слушает виртуальный вход kPlayerInBase + k:
//   stripId (моно: input) | -2 (стерео-канал: input_r = base+k) | -1 (не назначен).
std::vector<int> currentPatchOf(const EngineModel& m, Player& pl) {
    std::vector<int> patch(static_cast<size_t>(std::max(0, pl.channels())), -1);
    const int base = kPlayerInBase;
    for (int i = 0; i < m.stripCount.load(std::memory_order_relaxed); ++i) {
        const StripModel& st = m.strips[static_cast<size_t>(i)];
        const int inp = st.physInput.load(std::memory_order_relaxed);
        const int inpR = st.physInputR.load(std::memory_order_relaxed);
        const bool stereo = st.stereo.load(std::memory_order_relaxed) != 0;
        if (inp >= base && inp < base + static_cast<int>(patch.size()))
            patch[static_cast<size_t>(inp - base)] = i;
        if (stereo && inpR >= base && inpR < base + static_cast<int>(patch.size()))
            patch[static_cast<size_t>(inpR - base)] = -2;
        if (stereo && inpR < 0 && inp >= base && inp < base + static_cast<int>(patch.size()) - 1)
            patch[static_cast<size_t>(inp - base + 1)] = -2;   // авто: R = input+1
    }
    return patch;
}

// Применить патчинг к модели микшера: снять все виртуальные входы плеера,
// затем назначить по patch. Возвращает true, если что-то изменилось.
bool applyPatchToModel(EngineModel& m, const std::vector<int>& patch, int base) {
    bool changed = false;
    const int chan = static_cast<int>(patch.size());
    for (int i = 0; i < m.stripCount.load(std::memory_order_relaxed); ++i) {
        StripModel& st = m.strips[static_cast<size_t>(i)];
        const int inp = st.physInput.load(std::memory_order_relaxed);
        const int inpR = st.physInputR.load(std::memory_order_relaxed);
        const bool isPl = (inp >= base && inp < base + chan) || (inpR >= base && inpR < base + chan);
        if (isPl) {
            st.physInput.store(-1, std::memory_order_relaxed);
            st.physInputR.store(-1, std::memory_order_relaxed);
            changed = true;
        }
    }
    for (int k = 0; k < chan; ++k) {
        const int target = patch[static_cast<size_t>(k)];
        if (target < 0) continue;
        if (target == -2) {   // правый вход стерео-канала — назначим через L (k-1)
            continue;
        }
        if (target >= m.stripCount.load(std::memory_order_relaxed)) continue;
        StripModel& st = m.strips[static_cast<size_t>(target)];
        st.physInput.store(base + k, std::memory_order_relaxed);
        // Стерео-канал: если для следующего канала файла в патчинге -2, R = base+k+1.
        if (st.stereo.load(std::memory_order_relaxed) &&
            k + 1 < chan && patch[static_cast<size_t>(k + 1)] == -2) {
            st.physInputR.store(base + k + 1, std::memory_order_relaxed);
        } else {
            st.physInputR.store(-1, std::memory_order_relaxed);
        }
        changed = true;
    }
    return changed;
}

// Патчинг текущего трека: вернуть сохранённый патчинг (если есть) и, если он
// отличается от текущего состояния микшера, применить его. Возвращает true,
// если модель изменилась (нужна пересборка плана). Также поднимает сохранённый
// микшер каналов трека (gain/mute/solo).
bool restoreSavedPatch(Session& session) {
    Player& pl = session.player();
    const std::string path = pl.name();
    if (path.empty()) return false;
    // Микшер каналов файла (gain/mute/solo) — индивидуально для трека.
    pl.applyTrackStateForPath(path);
    std::vector<int> saved;
    if (!pl.trackPatchForPath(path, saved)) return false;
    EngineModel& m = session.model();
    if (currentPatchOf(m, pl) == saved) return false;
    if (!applyPatchToModel(m, saved, kPlayerInBase)) return false;
    m.bumpRevision();
    session.requestRecompile();
    return true;
}

// ---- Плейлист ⇄ плеер (режим «плейлист в памяти») ----
// Имя плейлиста, загруженного в плеер последним (для reload после правок).
std::mutex g_plMtx;
std::string g_loadedName;

// Имя плейлиста, загруженного в плеер (для statusJson — объявлена выше).
std::string loadedPlaylistName() {
    std::lock_guard<std::mutex> lk(g_plMtx);
    return g_loadedName;
}

// Треки плейлиста → PlayerTrack (index = позиция в списке).
std::vector<Player::PlayerTrack> tracksOf(const json& pj) {
    std::vector<Player::PlayerTrack> out;
    const auto& tr = pj.value("tracks", json::array());
    for (size_t i = 0; i < tr.size(); ++i) {
        Player::PlayerTrack t;
        t.path = tr[i].value("path", "");
        t.index = static_cast<int>(i);
        t.autoPlay = tr[i].value("autoPlay", false);
        out.push_back(std::move(t));
    }
    return out;
}

// Есть ли в плейлисте name треки (файл плейлиста читается с диска).
bool hasPlaylistTracks(const std::string& name) {
    json pj;
    return !name.empty() && readPlaylist(name, pj) && !tracksOf(pj).empty();
}

// Открывается ли файл как аудио (только заголовок, без декодирования).
bool audioReadable(const std::string& path, std::string& err) {
    if (path.empty()) { err = "пустой путь"; return false; }
    SF_INFO info{};
    SNDFILE* sf = sf_open(path.c_str(), SFM_READ, &info);
    if (!sf) { err = std::string("файл не читается: ") + sf_strerror(nullptr); return false; }
    sf_close(sf);
    if (info.channels <= 0 || info.frames <= 0 || info.samplerate <= 0) { err = "файл пуст или не аудио"; return false; }
    return true;
}

// Загрузить плейлист name в плеер (режим памяти).
// keepCurrent=true — после перезагрузки (правка списка) сохранить текущий
// трек/позицию/воспроизведение (если трек всё ещё в плейлисте);
// keepCurrent=false — выбрать первый валидный, позиция 0, не играет.
void loadPlaylistToPlayer(Session& session, const std::string& name, bool keepCurrent) {
    json pj;
    if (name.empty() || !readPlaylist(name, pj)) return;
    Player& pl = session.player();
    const bool samePl = pl.inPlaylistMode() && g_loadedName == name;
    const std::string keepPath = (keepCurrent && samePl) ? pl.name() : std::string();
    const int  keepPos    = (keepCurrent && samePl) ? pl.position() : 0;
    const bool wasPlaying = keepCurrent && samePl && pl.playing();
    const auto tracks = tracksOf(pj);
    pl.loadPlaylistInMemory(tracks);
    { std::lock_guard<std::mutex> lk(g_plMtx); g_loadedName = name; }
    if (!keepPath.empty()) {
        for (size_t i = 0; i < tracks.size(); ++i) {
            if (tracks[i].path == keepPath) {
                pl.selectPlaylistTrack(static_cast<int>(i));
                if (keepPos > 0) pl.seek(keepPos);
                if (wasPlaying) pl.play();
                restoreSavedPatch(session);
                break;
            }
        }
    } else if (tracks.size() == 1) {
        restoreSavedPatch(session);
    }
}

// Перезагрузить плейлист в плеере, если он там загружен (после правки списка).
void reloadIfLoaded(Session& session, const std::string& name) {
    if (!session.player().inPlaylistMode()) return;
    if (g_loadedName != name) return;
    loadPlaylistToPlayer(session, name, /*keepCurrent=*/true);
}

// Следующий (dir=+1) / предыдущий (dir=-1) валидный трек по списку треков
// (файл существует); по краям — закольцовывается. Нет текущего — первый/последний.
int stepValid(const std::vector<Player::PlayerTrack>& tracks, int cur, int dir) {
    const int n = static_cast<int>(tracks.size());
    if (n <= 0) return -1;
    auto valid = [&](int i) {
        std::error_code ec;
        return !tracks[static_cast<size_t>(i)].path.empty() && fs::exists(tracks[static_cast<size_t>(i)].path, ec);
    };
    if (cur < 0 || cur >= n || !valid(cur)) {
        // Нет текущего: next → первый, prev → последний.
        if (dir >= 0) {
            for (int i = 0; i < n; ++i) if (valid(i)) return i;
        } else {
            for (int i = n - 1; i >= 0; --i) if (valid(i)) return i;
        }
        return -1;
    }
    for (int k = 1; k <= n; ++k) {
        const int i = ((cur + dir * k) % n + n) % n;
        if (valid(i)) return i == cur ? -1 : i;   // единственный валидный → нет перехода
    }
    return -1;
}

} // namespace

void registerPlayerRoutes(httplib::Server* svr, Session& session) {

    // GET /api/player/status
    svr->Get("/api/player/status", [&session](const httplib::Request&, httplib::Response& res) {
        res.set_content(statusJson(session.player()).dump(), "application/json");
    });

    // GET /api/player/waveform → пики формы волны текущего файла.
    // ?path=... — пики указанного файла из кэша на диске (A: без декодирования).
    svr->Get("/api/player/waveform", [&session](const httplib::Request& req, httplib::Response& res) {
        Player& pl = session.player();
        std::vector<std::vector<float>> wf;
        int ch = pl.channels();
        int frames = pl.frames(), rate = pl.rate();
        const bool byPath = req.has_param("path") && !req.get_param_value("path").empty();
        if (byPath) {
            const std::string path = req.get_param_value("path");
            if (!pl.peaksForPath(path, wf)) { sendErr(res, 404, "no cached waveform"); return; }
            ch = static_cast<int>(wf.size());
            SF_INFO info{};
            if (SNDFILE* sf = sf_open(path.c_str(), SFM_READ, &info)) {
                frames = static_cast<int>(info.frames); rate = info.samplerate;
                sf_close(sf);
            }
        } else {
            wf = pl.waveform();
        }
        json peaks = json::array();
        for (int c = 0; c < ch && c < static_cast<int>(wf.size()); ++c) {
            json row = json::array();
            for (float v : wf[static_cast<size_t>(c)]) row.push_back(json(std::round(v * 1000.0f) / 1000.0f));
            peaks.push_back(std::move(row));
        }
        json r = { { "ok", true }, { "bins", pl.waveformBins() }, { "channels", ch },
                   { "frames", frames }, { "rate", rate }, { "peaks", peaks } };
        res.set_content(r.dump(), "application/json");
    });

    // POST /api/player/channel {"ch":0,"gain":1.0,"mute":false,"solo":false}
    // (или {"gain_db": -6}). Микшер каналов файла (RT-safe атомики).
    svr->Post("/api/player/channel", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            const auto j = json::parse(req.body.empty() ? "{}" : req.body);
            Player& pl = session.player();
            const int ch = j.value("ch", -1);
            if (ch < 0 || ch >= kPlayerMaxChannels) { sendErr(res, 400, "bad channel"); return; }
            if (j.contains("gain")) pl.setChannelGain(ch, std::clamp(j.value("gain", 1.0f), 0.0f, 4.0f));
            else if (j.contains("gain_db")) {
                const float db = std::clamp(j.value("gain_db", 0.0f), -60.0f, 12.0f);
                pl.setChannelGain(ch, db <= -60.0f ? 0.0f : std::pow(10.0f, db / 20.0f));
            }
            if (j.contains("mute")) pl.setChannelMute(ch, j.value("mute", false));
            if (j.contains("solo")) pl.setChannelSolo(ch, j.value("solo", false));
            // Сохраняем состояние микшера каналов для текущего трека (gain/mute/solo)
            // — поднимается при следующем выборе этого трека.
            {
                const std::string path = pl.name();
                const int n = std::min(pl.channels(), kPlayerMaxChannels);
                if (!path.empty() && n > 0) {
                    std::vector<Player::TrackMixChannel> mix(static_cast<size_t>(n));
                    for (int c = 0; c < n; ++c) {
                        mix[static_cast<size_t>(c)].gain = pl.channelGain(c);
                        mix[static_cast<size_t>(c)].mute = pl.channelMute(c);
                        mix[static_cast<size_t>(c)].solo = pl.channelSolo(c);
                    }
                    pl.saveTrackMixForPath(path, n, mix);
                }
            }
            res.set_content(json{ { "ok", true }, { "mix", channelMixJson(pl) } }.dump(), "application/json");
        } catch (const std::exception&) { sendErr(res, 400, "bad request"); }
    });

    // POST /api/player/mix_reset — сбросить микшер каналов файла (и сохранить
    // сброшенное состояние для текущего трека).
    svr->Post("/api/player/mix_reset", [&session](const httplib::Request&, httplib::Response& res) {
        Player& pl = session.player();
        pl.resetChannelMix();
        {
            const std::string path = pl.name();
            const int n = std::min(pl.channels(), kPlayerMaxChannels);
            if (!path.empty() && n > 0) {
                std::vector<Player::TrackMixChannel> mix(static_cast<size_t>(n));
                pl.saveTrackMixForPath(path, n, mix);
            }
        }
        res.set_content(json{ { "ok", true }, { "mix", channelMixJson(pl) } }.dump(), "application/json");
    });

    // POST /api/player/load_from_playlist {"name": "...", "index": 0} — выбрать трек
    // из плейлиста (плейлист в памяти, треки декодируются фоново).
    svr->Post("/api/player/load_from_playlist", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            const auto j = json::parse(req.body.empty() ? "{}" : req.body);
            const std::string name = j.value("name", currentPlaylist());
            const int idx = j.value("index", -1);
            json pj;
            if (name.empty() || !readPlaylist(name, pj)) { sendErr(res, 404, "плейлист не найден"); return; }
            if (!pj.contains("tracks") || !pj["tracks"].is_array() || idx < 0 ||
                idx >= static_cast<int>(pj["tracks"].size())) { sendErr(res, 400, "нет трека с таким индексом"); return; }
            Player& pl = session.player();
            if (!pl.inPlaylistMode() || g_loadedName != name) loadPlaylistToPlayer(session, name, /*keepCurrent=*/false);
            if (!pl.selectPlaylistTrack(idx)) { sendErr(res, 400, "трек недоступен (битый или нет пути)"); return; }
            restoreSavedPatch(session);
            res.set_content(statusJson(pl).dump(), "application/json");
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
        restoreSavedPatch(session);
        res.set_content(statusJson(pl).dump(), "application/json");
    });

    // ---- Патчинг каналов трека (индивидуально для каждого трека, в файле пиков) ----
    // GET /api/player/patch → {ok, path, channels, hasSaved, saved:[…]|null, current:[…]}
    svr->Get("/api/player/patch", [&session](const httplib::Request&, httplib::Response& res) {
        Player& pl = session.player();
        const std::string path = pl.name();
        std::vector<int> saved;
        const bool hasSaved = !path.empty() && pl.trackPatchForPath(path, saved);
        const std::vector<int> cur = currentPatchOf(session.model(), pl);
        res.set_content(json{ { "ok", true }, { "path", path }, { "channels", pl.channels() },
                              { "hasSaved", hasSaved },
                              { "saved", hasSaved ? json(saved) : json(nullptr) },
                              { "current", cur } }.dump(), "application/json");
    });

    // POST /api/player/patch/save — сохранить текущий патчинг для этого трека
    // (в .pk рядом с пиками). Ответ: {ok, saved:[…]}. Микшер каналов файла
    // (gain/mute/solo) сохраняется автоматически при каждом изменении.
    svr->Post("/api/player/patch/save", [&session](const httplib::Request&, httplib::Response& res) {
        Player& pl = session.player();
        if (pl.name().empty() || pl.channels() <= 0) { sendErr(res, 400, "файл не загружен"); return; }
        const std::vector<int> cur = currentPatchOf(session.model(), pl);
        pl.saveTrackPatch(cur);
        // Заодно фиксируем текущий микшер каналов трека.
        {
            const int n = std::min(pl.channels(), kPlayerMaxChannels);
            std::vector<Player::TrackMixChannel> mix(static_cast<size_t>(n));
            for (int c = 0; c < n; ++c) {
                mix[static_cast<size_t>(c)].gain = pl.channelGain(c);
                mix[static_cast<size_t>(c)].mute = pl.channelMute(c);
                mix[static_cast<size_t>(c)].solo = pl.channelSolo(c);
            }
            pl.saveTrackMixForPath(pl.name(), n, mix);
        }
        res.set_content(json{ { "ok", true }, { "saved", cur }, { "path", pl.name() } }.dump(), "application/json");
    });

    // POST /api/player/patch/apply — применить сохранённый патчинг этого трека
    // к микшеру (без ожидания смены трека).
    svr->Post("/api/player/patch/apply", [&session](const httplib::Request& req, httplib::Response& res) {
        Player& pl = session.player();
        if (pl.name().empty()) { sendErr(res, 400, "файл не загружен"); return; }
        std::vector<int> saved;
        if (req.body.empty()) {
            if (!pl.trackPatchForPath(pl.name(), saved)) { sendErr(res, 404, "для этого трека патчинг не сохранён"); return; }
        } else {
            try {
                const auto j = json::parse(req.body);
                saved = j.value("patch", std::vector<int>{});
            } catch (const std::exception&) { sendErr(res, 400, "bad request"); return; }
        }
        EngineModel& m = session.model();
        const bool changed = applyPatchToModel(m, saved, kPlayerInBase);
        if (changed) { m.bumpRevision(); session.requestRecompile(); }
        res.set_content(json{ { "ok", true }, { "changed", changed } }.dump(), "application/json");
    });

    // POST /api/player/upload — multipart (file): сохранить файл в каталог
    // плеера без загрузки в плеер (импорт в плейлист). Ответ: {ok, path, name}.
    svr->Post("/api/player/upload", [](const httplib::Request& req, httplib::Response& res) {
        if (!req.is_multipart_form_data()) { sendErr(res, 400, "нужен multipart с полем file"); return; }
        if (!req.form.has_file("file")) { sendErr(res, 400, "нет файла (поле file)"); return; }
        const auto fd = req.form.get_file("file");
        if (fd.content.empty()) { sendErr(res, 400, "пустой файл"); return; }
        std::error_code ec;
        fs::create_directories(playerDir(), ec);
        const std::string name = safeName(fd.filename.empty() ? "file" : fd.filename);
        const std::string path = playerDir() + "/" + name;
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(fd.content.data(), static_cast<std::streamsize>(fd.content.size()));
        if (!out) { sendErr(res, 500, "не удалось сохранить файл"); return; }
        std::string err;
        if (!audioReadable(path, err)) { sendErr(res, 400, err); return; }
        res.set_content(json{ { "ok", true }, { "path", path }, { "name", name } }.dump(), "application/json");
    });

    // GET /api/player/library — аудиофайлы в каталоге плеера (для добавления
    // в плейлист без импорта): {ok, files:[{name, path, size}]}.
    svr->Get("/api/player/library", [](const httplib::Request&, httplib::Response& res) {
        json files = json::array();
        std::error_code ec;
        for (const auto& ent : fs::directory_iterator(playerDir(), ec)) {
            if (!ent.is_regular_file()) continue;
            std::string ext = ent.path().extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (ext != ".wav" && ext != ".aif" && ext != ".aiff" && ext != ".flac" &&
                ext != ".ogg" && ext != ".mp3" && ext != ".m4a") continue;
            const std::string p = ent.path().string();
            std::error_code ec2;
            const auto sz = fs::file_size(ent.path(), ec2);
            files.push_back({ { "name", ent.path().filename().string() }, { "path", p },
                              { "size", ec2 ? 0 : static_cast<int64_t>(sz) },
                              { "exists", true } });
        }
        std::sort(files.begin(), files.end(), [](const json& a, const json& b) {
            return a.value("name", "") < b.value("name", "");
        });
        res.set_content(json{ { "ok", true }, { "files", files } }.dump(), "application/json");
    });

    // POST /api/player/unload — освободить файл.
    svr->Post("/api/player/unload", [&session](const httplib::Request&, httplib::Response& res) {
        session.player().unload();
        res.set_content(statusJson(session.player()).dump(), "application/json");
    });

    // POST /api/player/play — PLAY (единая логика):
    //   * нет выбранного трека → выбрать первый валидный плейлиста и играть;
    //   * выбран — играть с начала (позиция 0).
    svr->Post("/api/player/play", [&session](const httplib::Request&, httplib::Response& res) {
        Player& pl = session.player();
        // Не в режиме плейлиста и ничего не загружено — берём текущий
        // плейлист (или первый с треками) и грузим его в память: кнопка
        // PLAY мастера играет «текущий трек плейлиста» даже после старта.
        if (!pl.inPlaylistMode() && pl.channels() <= 0) {
            std::string name = currentPlaylist();
            json pj;
            if (name.empty() || !readPlaylist(name, pj) || tracksOf(pj).empty()) {
                std::error_code ec;
                for (const auto& ent : fs::directory_iterator(playlistsDir(), ec)) {
                    if (!ent.is_regular_file() || ent.path().extension() != ".json") continue;
                    const std::string n = ent.path().stem().string();
                    json t;
                    if (readPlaylist(n, t) && !tracksOf(t).empty()) { name = n; setCurrentPlaylist(name); break; }
                }
            }
            if (!name.empty() && readPlaylist(name, pj) && !tracksOf(pj).empty())
                loadPlaylistToPlayer(session, name, /*keepCurrent=*/false);
        }
        if (pl.inPlaylistMode()) {
            if (pl.playlistIndex() < 0) {
                // Нет выбранного — первый валидный.
                json pj;
                if (!g_loadedName.empty() && readPlaylist(g_loadedName, pj)) {
                    const auto tracks = tracksOf(pj);
                    const int first = stepValid(tracks, -1, +1);
                    if (first >= 0) pl.selectPlaylistTrack(first);
                }
            }
            if (pl.channels() <= 0) { sendErr(res, 400, "нет трека для воспроизведения"); return; }
            pl.seek(0);
            pl.play();
            res.set_content(statusJson(pl).dump(), "application/json");
            return;
        }
        if (pl.channels() <= 0) { sendErr(res, 400, "файл не загружен"); return; }
        // Конец файла / играем с начала (PLAY — с начала выбранного).
        pl.seek(0);
        pl.play();
        res.set_content(statusJson(pl).dump(), "application/json");
    });

    // POST /api/player/next | /api/player/prev — переход по валидным трекам
    // плейлиста (обход битых, зацикловывание по краям). Если играли — продолжаем
    // играть новый (с начала), если нет — просто выбираем.
    auto stepTrack = [&session](int dir, httplib::Response& res) {
        Player& pl = session.player();
        json pj;
        if (!pl.inPlaylistMode() || g_loadedName.empty() || !readPlaylist(g_loadedName, pj)) {
            sendErr(res, 400, "плейлист не загружен"); return;
        }
        const auto tracks = tracksOf(pj);
        const int cur = pl.playlistIndex();
        const int nxt = stepValid(tracks, cur, dir);
        if (nxt < 0) { res.set_content(statusJson(pl).dump(), "application/json"); return; }
        const bool wasPlaying = pl.playing();
        if (pl.selectPlaylistTrack(nxt) && wasPlaying) { pl.seek(0); pl.play(); }
        restoreSavedPatch(session);
        res.set_content(statusJson(pl).dump(), "application/json");
    };
    svr->Post("/api/player/next", [stepTrack](const httplib::Request&, httplib::Response& res) { stepTrack(+1, res); });
    svr->Post("/api/player/prev", [stepTrack](const httplib::Request&, httplib::Response& res) { stepTrack(-1, res); });

    // POST /api/player/jump {"index": N} — клик по треку плейлиста (единая логика):
    //   * не выбран/другой трек → остановить, выбрать его (не играет);
    //   * тот же и НЕ играет → играть с начала;
    //   * тот же и играет → пауза.
    svr->Post("/api/player/jump", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            Player& pl = session.player();
            if (!pl.inPlaylistMode()) { sendErr(res, 400, "плейлист не загружен"); return; }
            const auto j = json::parse(req.body.empty() ? "{}" : req.body);
            const int idx = j.value("index", -1);
            json pj;
            if (g_loadedName.empty() || !readPlaylist(g_loadedName, pj)) { sendErr(res, 404, "плейлист не найден"); return; }
            const auto tracks = tracksOf(pj);
            if (idx < 0 || idx >= static_cast<int>(tracks.size())) { sendErr(res, 400, "нет трека с таким индексом"); return; }
            std::error_code ec;
            if (tracks[static_cast<size_t>(idx)].path.empty() || !fs::exists(tracks[static_cast<size_t>(idx)].path, ec)) {
                res.set_content(statusJson(pl).dump(), "application/json"); return;   // битый — игнорируем
            }
            const int cur = pl.playlistIndex();
            if (cur == idx) {
                if (pl.playing()) pl.pause();
                else { pl.seek(0); pl.play(); }
            } else {
                // Другой трек: стоп + выбор (не играет).
                pl.selectPlaylistTrack(idx);
                restoreSavedPatch(session);
            }
            res.set_content(statusJson(pl).dump(), "application/json");
        } catch (const std::exception&) { sendErr(res, 400, "bad request"); }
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

    // POST /api/playlist/select {name} — выбрать плейлист: стоп + загрузить
    // все его треки в память (фоново) + выбрать первый валидный (не играет).
    svr->Post("/api/playlist/select", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            const auto j = json::parse(req.body.empty() ? "{}" : req.body);
            const std::string name = safeName(j.value("name", ""), "");
            json pj;
            if (name.empty() || !readPlaylist(name, pj)) { sendErr(res, 404, "плейлист не найден"); return; }
            setCurrentPlaylist(name);
            session.player().stop();
            loadPlaylistToPlayer(session, name, /*keepCurrent=*/false);
            res.set_content(json{ { "ok", true }, { "current", name }, { "status", statusJson(session.player()) } }.dump(), "application/json");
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
                if (g_loadedName == from) g_loadedName = to;
            }
            res.set_content(json{ { "ok", true }, { "name", toRaw }, { "current", currentPlaylist() } }.dump(), "application/json");
        } catch (const std::exception&) { sendErr(res, 400, "bad request"); }
    });

    // DELETE /api/playlist/remove?name=
    svr->Delete("/api/playlist/remove", [&session](const httplib::Request& req, httplib::Response& res) {
        const std::string name = req.has_param("name") ? safeName(req.get_param_value("name"), "") : "";
        if (name.empty()) { sendErr(res, 400, "нужно имя"); return; }
        std::error_code ec;
        if (!fs::remove(playlistPath(name), ec) || ec) { sendErr(res, 404, "плейлист не найден"); return; }
        if (currentPlaylist() == name) setCurrentPlaylist("");
        if (g_loadedName == name) { session.player().unloadPlaylistInMemory(); g_loadedName.clear(); }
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
                               { "autoPlay", t.value("autoPlay", false) },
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
            if (!audioReadable(path, err)) { sendErr(res, 400, err); return; }
            json pj;
            if (!readPlaylist(name, pj)) pj = { { "name", name }, { "tracks", json::array() } };
            json& tr = pj["tracks"];
            if (!tr.is_array()) tr = json::array();
            tr.push_back({ { "path", path }, { "title", j.value("title", baseName(path)) },
                           { "autoPlay", j.value("autoPlay", false) } });
            if (!writePlaylist(name, pj)) { sendErr(res, 500, "не удалось записать плейлист"); return; }
            reloadIfLoaded(session, name);
            json r = { { "ok", true }, { "status", statusJson(session.player()) } };
            res.set_content(r.dump(), "application/json");
        } catch (const std::exception&) { sendErr(res, 400, "bad request"); }
    });

    // POST /api/playlist/remove_track {name?, index}
    svr->Post("/api/playlist/remove_track", [&session](const httplib::Request& req, httplib::Response& res) {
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
            reloadIfLoaded(session, name);
            res.set_content(json{ { "ok", true }, { "status", statusJson(session.player()) } }.dump(), "application/json");
        } catch (const std::exception&) { sendErr(res, 400, "bad request"); }
    });

    // POST /api/playlist/auto_play {name?, index, autoPlay} — флаг автоперехода:
    // автопереход на трек с autoPlay=true продолжает играть, с false — стоп.
    svr->Post("/api/playlist/auto_play", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            const auto j = json::parse(req.body.empty() ? "{}" : req.body);
            const std::string name = safeName(j.contains("name") ? j.value("name", "") : currentPlaylist(), "");
            const int idx = j.value("index", -1);
            const bool on = j.value("autoPlay", false);
            json pj;
            if (!readPlaylist(name, pj)) { sendErr(res, 404, "плейлист не найден"); return; }
            auto& tr = pj["tracks"];
            if (!tr.is_array() || idx < 0 || idx >= static_cast<int>(tr.size())) { sendErr(res, 400, "нет трека"); return; }
            tr[idx]["autoPlay"] = on;
            if (!writePlaylist(name, pj)) { sendErr(res, 500, "не удалось записать плейлист"); return; }
            reloadIfLoaded(session, name);
            res.set_content(json{ { "ok", true } }.dump(), "application/json");
        } catch (const std::exception&) { sendErr(res, 400, "bad request"); }
    });

    // POST /api/playlist/move_track {name?, from, to}
    svr->Post("/api/playlist/move_track", [&session](const httplib::Request& req, httplib::Response& res) {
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
            reloadIfLoaded(session, name);
            res.set_content(json{ { "ok", true }, { "status", statusJson(session.player()) } }.dump(), "application/json");
        } catch (const std::exception&) { sendErr(res, 400, "bad request"); }
    });
}

} // namespace mixg::api
