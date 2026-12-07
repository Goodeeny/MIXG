// MIX.G — HTTP-роуты микшера. Вынесено из Api.cpp.
#pragma once

namespace httplib { class Server; }
namespace mixg { class Session; }

namespace mixg::api {

// /api/state, strip/slot/entity/bus/aux/fx, /api/route, /api/slot/sidechain,
// /api/output/*, /api/routing.
void registerMixerRoutes(httplib::Server* svr, Session& session);

} // namespace mixg::api
