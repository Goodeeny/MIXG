// MIX.G — push-потоки метрок/спектра (SSE) для UI.
//
// Один持久 SSE-поток: сервер сам пушит кадры с заданной частотой, без
// per-tick round-trip (RTT Wi-Fi убран из критического пути), с самопропуском
// (backpressure — если клиент медленный, тик просто растягивается). Кадр —
// бинарный (MeterFrame.h), SSE-обёртка в base64 (EventSource авто-reconnect).
#pragma once

namespace httplib { class Server; }
namespace mixg { class Session; }

namespace mixg::api {

// GET /api/frames?hz=N          — метры (стрипы/шины/aux/fx/master), SSE.
// GET /api/spectrum/stream?...  — спектр активного EQ-слота, SSE (ленивый).
void registerFrameRoutes(httplib::Server* svr, Session& session);

} // namespace mixg::api
