// MIX.G — HTTP-роуты сессий (/api/session/*), вынесены из Api.cpp.
#pragma once

namespace httplib { class Server; }
namespace mixg { class Session; }

namespace mixg::api {

// Регистрирует /api/session/{list,remove,save,layout,load} на svr.
void registerSessionRoutes(httplib::Server* svr, Session& session);

} // namespace mixg::api
