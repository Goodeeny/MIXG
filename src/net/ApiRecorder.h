// MIX.G — HTTP-роуты многоканального рекордера (/api/recorder/*).
//
//   GET  /api/recorder/status → { ok, recording, seconds, frames, channels,
//                                 rate, file, dir, sources:[{code,label}],
//                                 overflows, error }
//   GET  /api/recorder/sources → { ok, items:[{code,label,group}] } — все
//                                доступные источники записи (мастер, сабгруппы,
//                                AUX, FX) по текущей сессии/плану.
//   POST /api/recorder/sources { sources:[code,…] } — выбрать источники
//                                (порядок = порядок каналов WAV).
//   POST /api/recorder/start { sources?:[code,…] } — начать запись.
//   POST /api/recorder/stop  — остановить запись (файл дописывается).
//   POST /api/recorder/dir   { dir:"/path" } — каталог для файлов.
#pragma once

namespace httplib { class Server; }
namespace mixg { class Session; }

namespace mixg::api {

void registerRecorderRoutes(httplib::Server* svr, Session& session);

} // namespace mixg::api
