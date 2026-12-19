// MIX.G — HTTP-роуты многоканального плеера (/api/player/*).
//
// Плеер — источник для виртуальных входов каналов: physInput = 1000 + канал
// файла (kPlayerInBase, см. control/Player.h). Назначение — через обычный
// /api/entity/update {"kind":"strip","ch":N,"input":1000+k}.
//
//   POST /api/player/load  — загрузить файл: либо multipart (поле "file"),
//                            либо JSON {"path": "/abs/path.wav"}
//   POST /api/player/play   POST /api/player/pause   POST /api/player/stop
//   POST /api/player/seek {frame}   POST /api/player/loop {on}
//   POST /api/player/load_from_playlist {name, index} — выбрать трек из плейлиста
//   GET  /api/player/waveform → {ok, bins, channels, peaks: [[…],[…]], frames, rate}
//   GET  /api/player/status → {ok, loaded, playing, loop, position, frames,
//                              rate, engineRate, channels, name, base}
//
//   Плейлисты (файлы ~/.config/mixg/playlists/<имя>.json = {name, tracks:[{path,title}]}):
//   GET  /api/playlist/list            → {ok, current, items:[{name, count}]}
//   POST /api/playlist/create {name}   POST /api/playlist/select {name}
//   POST /api/playlist/rename {from,to}   DELETE /api/playlist/remove?name=
//   GET  /api/playlist/get?name=       → {ok, name, tracks:[{path,title,exists}]}
//   POST /api/playlist/add {name, path, title?}
//   POST /api/playlist/remove_track {name, index}
//   POST /api/playlist/move_track {name, from, to}
#pragma once

namespace httplib { class Server; }
namespace mixg { class Session; }

namespace mixg::api {

void registerPlayerRoutes(httplib::Server* svr, Session& session);

} // namespace mixg::api
