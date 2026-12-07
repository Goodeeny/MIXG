// MIX.G — HTTP-роуты CLAP-state/files для слота (/api/slot/state*, outputs).
#pragma once

namespace httplib { class Server; }
namespace mixg { class Session; }

namespace mixg::api {

// /api/slot/state (GET/POST), /api/slot/state/upload, /api/slot/outputs.
void registerClapStateRoutes(httplib::Server* svr, Session& session);

} // namespace mixg::api
