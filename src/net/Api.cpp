#include "net/Api.h"

#include "transport/TransportConfig.h"
#include "clap/PluginBridge.h"
#include "clap/Scanner.h"
#include "control/EntityOps.h"
#include "control/SessionStore.h"
#include "plan/KernelRegistry.h"
#include "plan/PlanMatrix.h"
#include "net/SlotSnapshot.h"
#include "net/ApiSession.h"
#include "net/ApiClapState.h"
#include "net/ApiPresets.h"
#include "net/ApiShow.h"
#include "net/ApiPlayer.h"
#include "net/ApiRecorder.h"
#include "net/ApiPlugins.h"
#include "net/ApiEngine.h"
#include "net/ApiMixer.h"
#include "net/ApiFrames.h"

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <cstdlib>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

using json = nlohmann::json;

namespace mixg {
namespace {

} // namespace

Api::Api(Session& s) : session_(s) {}

bool Api::start(const std::string& bindAddr, int port, std::string& err) {
    auto* svr = new httplib::Server();
    server_ = svr;
    // Загрузка аудиофайлов в плеер (multipart) и CLAP-состояний: дефолтные
    // 100 МБ httplib мало для 8-канального WAV (5 мин 16 бит ≈ 230 МБ).
    svr->set_payload_max_length(1024ull * 1024 * 1024);   // 1 ГиБ

    // Движок/транспорт/спектр — ApiEngine.cpp.
    api::registerEngineRoutes(svr, session_);

    // Микшер (state/strip/slot/entity/bus/aux/fx/route/output/sidechain) — ApiMixer.cpp.
    api::registerMixerRoutes(svr, session_);
    // Плагины/слоты (каталог, добавление CLAP, параметры, метры, графики) — ApiPlugins.cpp.
    api::registerPluginRoutes(svr, session_);
    // --- Сессии — ApiSession.cpp ---
    api::registerSessionRoutes(svr, session_);
    // --- CLAP state/files слота — см. ApiClapState.cpp ---
    api::registerClapStateRoutes(svr, session_);
    // --- Пресеты плагинов (/api/presets/*) — ApiPresets.cpp ---
    api::registerPresetRoutes(svr, session_);
    // --- Шоу/сцены (/api/show/*) — ApiShow.cpp ---
    api::registerShowRoutes(svr, session_);
    // --- Многоканальный плеер (/api/player/*) — ApiPlayer.cpp ---
    api::registerPlayerRoutes(svr, session_);
    // --- Многоканальный рекордер (/api/recorder/*) — ApiRecorder.cpp ---
    api::registerRecorderRoutes(svr, session_);
    // --- Push-потоки метрок/спектра (SSE) — ApiFrames.cpp ---
    api::registerFrameRoutes(svr, session_);

    // Отдаём статику UI. Путь ищем относительно бинарника и CWD:
    //   ./web (запуск из корня репо) и ../web (запуск из build/).
    for (const char* dir : { "web", "../web" }) {
        if (svr->set_mount_point("/", dir)) break;
    }
    // UI — код, который меняется вместе с движком. Без no-store браузер
    // держит старые .js и «EDIT не работает» — это была именно кэш-копия.
    svr->set_post_routing_handler([](const httplib::Request&, httplib::Response& res) {
        res.set_header("Cache-Control", "no-store, no-cache, must-revalidate");
        res.set_header("Pragma", "no-cache");
    });
    // Корень → UI микшера.
    svr->Get("/", [](const httplib::Request&, httplib::Response& res) {
        res.set_redirect("/ui/index.html");
    });

    std::thread([this, svr, bindAddr, port]() {
        svr->listen(bindAddr.c_str(), port);
    }).detach();

    (void)err;
    return true;
}

void Api::stop() {
    if (server_) {
        static_cast<httplib::Server*>(server_)->stop();
        delete static_cast<httplib::Server*>(server_);
        server_ = nullptr;
    }
}

} // namespace mixg
