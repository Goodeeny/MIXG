// MIX.G — HTTP-роуты движка/транспорта/спектра. Вынесено из Api.cpp.
#pragma once

namespace httplib { class Server; }
namespace mixg { class Session; }

namespace mixg::api {

// /api/status, /api/devices, /api/engine/{start,stop}, /api/spectrum, /api/spectrum/tap.
void registerEngineRoutes(httplib::Server* svr, Session& session);

} // namespace mixg::api
