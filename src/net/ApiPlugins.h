// MIX.G — HTTP-роуты плагинов/слотов (каталог, добавление CLAP, параметры,
// метры, графики слота). Вынесено из Api.cpp.
#pragma once

namespace httplib { class Server; }
namespace mixg { class Session; }

namespace mixg::api {

// /api/plugins, /api/slot/add_plugin, /api/slot/params, /api/slot/meters,
// /api/slot/plots, /api/slot/plot, /api/slot/capture.
void registerPluginRoutes(httplib::Server* svr, Session& session);

} // namespace mixg::api
