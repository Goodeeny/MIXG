// MIX.G — HTTP-роуты пресетов плагинов (/api/presets/*).
//
// Пресет — снимок слота: значения параметров нативного ядра (values[]),
// настройки ключа/сайдчейна (sc) и состояние CLAP-плагина (base64).
// Файлы лежат на движке: ~/.config/mixg/presets/<typeKey>/<name>.json
// (typeKey — безопасное имя из slot.type; для CLAP — clap_<pluginId>).
// Пресеты общие для всех браузеров и едут вместе с шоу.
#pragma once

namespace httplib { class Server; }
namespace mixg { class Session; }

namespace mixg::api {

// GET  /api/presets/list?type=eq8
// POST /api/presets/save {kind, ch, slot, type, name}
// POST /api/presets/load {kind, ch, slot, type, name}
// DELETE /api/presets/remove?type=&name=
void registerPresetRoutes(httplib::Server* svr, Session& session);

} // namespace mixg::api
