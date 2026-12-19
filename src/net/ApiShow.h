// MIX.G — HTTP-роуты шоу/сцен (/api/show/*, /api/show/scene/*).
//
// Шоу = именованный проект: директория ~/.config/mixg/shows/<show>/,
// внутри show.json (метаданные) и scenes/<name>.json (снимок модели, формат
// сессии SessionStore — звук + раскладка UI).
// Сцена — снимок состояния микса; recall = загрузка снимка в движок.
#pragma once

namespace httplib { class Server; }
namespace mixg { class Session; }

namespace mixg::api {

// GET  /api/show/list
// POST /api/show/create {name}
// POST /api/show/select {name}
// DELETE /api/show/remove?name=
// GET  /api/show/scene/list?show=
// POST /api/show/scene/save {show?, name, layout?}
// POST /api/show/scene/recall {show?, name}
// POST /api/show/scene/rename {show?, from, to}
// DELETE /api/show/scene/remove?show=&name=
void registerShowRoutes(httplib::Server* svr, Session& session);

} // namespace mixg::api
