// MIX.G — HTTP/JSON API поверх cpp-httplib.
// Ни один HTTP-поток не пишет в RT напрямую: правки идут в Session,
// структурная правка → пересборка плана → атомарная публикация.
#pragma once

#include "control/Session.h"

#include <string>

namespace mixg {

class Api {
public:
    explicit Api(Session& s);

    // Запуск HTTP-сервера в отдельном потоке. bindAddr = "0.0.0.0" по умолчанию.
    bool start(const std::string& bindAddr, int port, std::string& err);
    void stop();

private:
    Session& session_;
    void*    server_ = nullptr; // httplib::Server (скрываем зависимость в .cpp)
};

} // namespace mixg
