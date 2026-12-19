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
//   GET  /api/player/status → {ok, loaded, playing, loop, position, frames,
//                              rate, engineRate, channels, name, base}
#pragma once

namespace httplib { class Server; }
namespace mixg { class Session; }

namespace mixg::api {

void registerPlayerRoutes(httplib::Server* svr, Session& session);

} // namespace mixg::api
