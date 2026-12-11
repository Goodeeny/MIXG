// MIX.G — push-потоки метрок/спектра (SSE). См. ApiFrames.h.
#include "net/ApiFrames.h"

#include "control/Session.h"
#include "core/Spectrum.h"
#include "net/MeterFrame.h"

#include <httplib.h>

#include <atomic>
#include <chrono>
#include <string>
#include <thread>

namespace mixg::api {
namespace {

// base64 для SSE (EventSource — текстовый протокол).
std::string base64(const uint8_t* data, size_t len) {
    static const char* k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((len + 2) / 3 * 4);
    size_t i = 0;
    for (; i + 3 <= len; i += 3) {
        const uint32_t v = (data[i] << 16) | (data[i+1] << 8) | data[i+2];
        out.push_back(k[(v >> 18) & 63]); out.push_back(k[(v >> 12) & 63]);
        out.push_back(k[(v >> 6) & 63]);  out.push_back(k[v & 63]);
    }
    if (i < len) {
        uint32_t v = data[i] << 16;
        if (i + 1 < len) v |= data[i+1] << 8;
        out.push_back(k[(v >> 18) & 63]); out.push_back(k[(v >> 12) & 63]);
        out.push_back((i + 1 < len) ? k[(v >> 6) & 63] : '=');
        out.push_back('=');
    }
    return out;
}

int clampHz(int hz) { if (hz < 1) hz = 1; if (hz > 60) hz = 60; return hz; }

// Общий SSE-провайдер: на каждый вызов — пауза до следующего тика, собрать
// кадр функцией build(), отправить base64 в data:. Возвращает false при
// обрыве соединения (sink.write == false) — httplib завершит поток.
template <class BuildFn>
bool sseLoop(httplib::DataSink& sink, int hz, BuildFn&& build) {
    using clock = std::chrono::steady_clock;
    const auto period = std::chrono::microseconds(1000000 / clampHz(hz));
    auto next = clock::now();
    for (;;) {
        next += period;
        std::this_thread::sleep_until(next);
        // Если клиент «отстаёт» больше чем на тик — не копим, догоняем.
        const auto now = clock::now();
        if (next < now - period) next = now;

        if (!sink.is_writable()) return false;
        const std::vector<uint8_t> frame = build();
        std::string msg;
        msg.reserve(frame.size() * 4 / 3 + 16);
        msg += "data: ";
        msg += base64(frame.data(), frame.size());
        msg += "\n\n";
        if (!sink.write(msg.data(), msg.size())) return false;
    }
}

} // namespace

void registerFrameRoutes(httplib::Server* svr, Session& session) {
    // ---- Метры: SSE /api/frames?hz=N ----
    svr->Get("/api/frames", [&session](const httplib::Request& req, httplib::Response& res) {
        const int hz = clampHz(req.has_param("hz") ? std::stoi(req.get_param_value("hz")) : 20);
        res.set_header("Cache-Control", "no-store");
        res.set_header("X-Accel-Buffering", "no");
        auto seq = std::make_shared<uint32_t>(0);
        res.set_chunked_content_provider(
            "text/event-stream",
            [&session, seq, hz](size_t, httplib::DataSink& sink) {
                return sseLoop(sink, hz, [&session, seq]() {
                    return buildMeterFrame(session.plan(), (*seq)++);
                });
            },
            [](bool) {});
    });

    // ---- Спектр: SSE /api/spectrum/stream?kind=&ch=&slot=&hz=&bins= ----
    svr->Get("/api/spectrum/stream", [&session](const httplib::Request& req, httplib::Response& res) {
        const std::string kind = req.has_param("kind") ? req.get_param_value("kind") : "strip";
        const int ch   = req.has_param("ch")   ? std::stoi(req.get_param_value("ch"))   : -1;
        const int slot = req.has_param("slot") ? std::stoi(req.get_param_value("slot")) : -1;
        const int hz   = clampHz(req.has_param("hz") ? std::stoi(req.get_param_value("hz")) : 25);
        int bins = req.has_param("bins") ? std::stoi(req.get_param_value("bins")) : kSpectrumBins;
        if (bins < 16) bins = 16;
        if (bins > kSpectrumBins) bins = kSpectrumBins;

        // Тап на нужный слот (дешёвая операция без пересборки).
        if (ch >= 0 && slot >= 0) session.setSpectrumTap(kind, ch, slot);
        res.set_header("Cache-Control", "no-store");
        res.set_header("X-Accel-Buffering", "no");
        auto seq = std::make_shared<uint32_t>(0);
        auto subscribed = std::make_shared<bool>(false);
        const bool useTap = (ch >= 0 && slot >= 0);
        res.set_chunked_content_provider(
            "text/event-stream",
            [&session, seq, bins, subscribed, useTap, hz](size_t, httplib::DataSink& sink) {
                // Первый кадр — регистрируем подписчика (FFT включается только
                // при наличии подписчиков и считается control-loop ~20 Гц).
                if (!*subscribed) { *subscribed = true; session.spectrumSubscribe(); }
                return sseLoop(sink, hz, [&session, seq, bins, useTap]() {
                    // FFT считает control-loop; здесь только ЛЁГКИЙ снимок (read).
                    SpectrumAnalyzer& sa = session.spectrum();
                    static thread_local float sbuf[kSpectrumBins];
                    int n = 0;
                    if (sa.ready()) {
                        if (useTap) n = sa.tap().read(sbuf, bins);
                        else        n = sa.master().read(sbuf, bins);
                    }
                    return buildMeterFrame(session.plan(), (*seq)++, sbuf, n);
                });
            },
            [&session, subscribed](bool) {
                // Клиент отключился — снимаем тап и уменьшаем счётчик.
                session.clearSpectrumTap();
                if (*subscribed) { *subscribed = false; session.spectrumUnsubscribe(); }
            });
    });
}

} // namespace mixg::api
