// MIX.G — HTTP-роуты движка/транспорта/спектра. Вынесено из Api::start.
#include "net/ApiEngine.h"

#include "control/Session.h"
#include "control/RtCpus.h"
#include "transport/TransportConfig.h"
#include "dsp/GlobalTempo.h"

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <string>
#include <vector>
#include <cstdio>
#include <chrono>
#include <thread>

#if defined(MIXG_HAVE_ALSA)
#include <alsa/asoundlib.h>
#endif

using json = nlohmann::json;

namespace mixg::api {
namespace {

// Опережающее объявление (определение ниже): максимум каналов PCM.
int probeMaxChannels(const std::string& name, bool playback);

// Перечисление HW-устройств ALSA (только "hw:X,Y" — прямой доступ к карте,
// без dmix/plug-слоёв: нам нужен эксклюзивный низколатентный путь).
std::vector<json> listHwDevices() {
    std::vector<json> out;
#if defined(MIXG_HAVE_ALSA)
    // Имена/описания карт из /proc/asound/cards для читаемых подписей.
    auto cards = json::object();
    for (int card = 0; card < 32; ++card) {
        char path[64];
        std::snprintf(path, sizeof path, "/proc/asound/card%d/id", card);
        FILE* f = std::fopen(path, "r");
        if (!f) continue;
        char id[64] = {0};
        if (std::fgets(id, sizeof id, f)) {
            std::string s(id);
            while (!s.empty() && (s.back() == '\n' || s.back() == ' ')) s.pop_back();
            cards[std::to_string(card)] = s;
        }
        std::fclose(f);
    }

    void** hints = nullptr;
    if (snd_device_name_hint(-1, "pcm", &hints) == 0) {
        for (void** h = hints; h && *h; ++h) {
            char* name = snd_device_name_get_hint(*h, "NAME");
            char* desc = snd_device_name_get_hint(*h, "DESC");
            char* ioid = snd_device_name_get_hint(*h, "IOID");
            if (name) {
                std::string n(name);
                // Только "hw:C,D" — физические устройства карт.
                if (n.rfind("hw:", 0) == 0) {
                    std::string io = ioid ? ioid : "";
                    json dev = { { "id", n }, { "name", desc ? desc : n } };
                    // IOID: "Input" / "Output" / null (оба).
                    if (io == "Input")       dev["io"] = "in";
                    else if (io == "Output") dev["io"] = "out";
                    else                     dev["io"] = "both";
                    // Число каналов устройства (из hw_params channels_max).
                    // Устройство может быть любое — каналы задаёт карта.
                    const int outCh = probeMaxChannels(n.c_str(), true);
                    const int inCh  = probeMaxChannels(n.c_str(), false);
                    if (outCh > 0) dev["out_ch"] = outCh;
                    if (inCh  > 0) dev["in_ch"]  = inCh;
                    out.push_back(std::move(dev));
                }
            }
            if (name) std::free(name);
            if (desc) std::free(desc);
            if (ioid) std::free(ioid);
        }
        snd_device_name_free_hint(hints);
    }
    // Карта id + числовой hw:X,Y — для подписи и совместимости с движком.
    for (auto& d : out) {
        const std::string id = d["id"];
        // hw:CARD=X18XR18,DEV=0 -> карта X18XR18, устройство 0
        const auto cpos = id.find("CARD=");
        const auto dpos = id.find("DEV=");
        if (cpos != std::string::npos) {
            std::string card = id.substr(cpos + 5,
                (id.find(',', cpos) == std::string::npos ? id.size() : id.find(',', cpos)) - (cpos + 5));
            if (cards.contains(card)) d["card"] = cards[card];
            // Найти номер карты по id (сравниваем с /proc/asound/cardN/id).
            for (auto it = cards.begin(); it != cards.end(); ++it) {
                if (it.value() == card) {
                    std::string dev = dpos != std::string::npos ? id.substr(dpos + 4) : "0";
                    d["hw_num"] = "hw:" + it.key() + "," + dev;
                    break;
                }
            }
        }
    }
#endif
    return out;
}

// Максимальное число каналов устройства для потока (capture/playback).
// Открываем PCM, читаем channels_max, закрываем. Неудача (-1) — устройство
// занято/недоступно; тогда вызывающий берёт дефолт.
int probeMaxChannels(const std::string& name, bool playback) {
    int maxCh = -1;
#if defined(MIXG_HAVE_ALSA)
    snd_pcm_t* pcm = nullptr;
    const auto stream = playback ? SND_PCM_STREAM_PLAYBACK : SND_PCM_STREAM_CAPTURE;
    if (snd_pcm_open(&pcm, name.c_str(), stream, SND_PCM_NONBLOCK) < 0) return -1;
    snd_pcm_hw_params_t* hwp = nullptr;
    snd_pcm_hw_params_alloca(&hwp);
    if (snd_pcm_hw_params_any(pcm, hwp) >= 0) {
        unsigned mc = 0;
        if (snd_pcm_hw_params_get_channels_max(hwp, &mc) >= 0)
            maxCh = static_cast<int>(mc);
    }
    snd_pcm_close(pcm);
#else
    (void)name; (void)playback;
#endif
    return maxCh;
}

} // namespace

void registerEngineRoutes(httplib::Server* svr, Session& session) {
    // POST /api/tempo {"bpm":128} — глобальный темп для tap-синхронизации.
    svr->Post("/api/tempo", [](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body.empty() ? "{}" : req.body);
            const float bpm = j.value("bpm", 0.0f);
            dsp::setTempoBpm(bpm);
            json r = { { "ok", true }, { "bpm", dsp::tempoBpm() } };
            res.set_content(r.dump(), "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });
    // GET /api/tempo — текущий темп.
    svr->Get("/api/tempo", [](const httplib::Request&, httplib::Response& res) {
        json r = { { "bpm", dsp::tempoBpm() } };
        res.set_content(r.dump(), "application/json");
    });
    // GET /api/status — здоровье движка.
    svr->Get("/api/status", [&session](const httplib::Request&, httplib::Response& res) {
        auto st = session.status();
        json j = {
            { "running", st.running },
            { "device_in", st.deviceIn },
            { "device_out", st.deviceOut },
            { "period", st.period },
            { "rate", st.rate },
            { "in_ch", st.inCh },
            { "out_ch", st.outCh },
            { "xruns", st.xruns },
            { "reconnects", st.reconnects },
            { "device_lost", st.deviceLost },
            { "input_peaks", session.inputPeaks() },
            { "avg_proc_us", st.avgProcUs },
            { "max_proc_us", st.maxProcUs },
            // wake→write: сколько целиком занял блок от пробуждения до записи.
            { "avg_wake_us", st.avgWakeUs },
            { "max_wake_us", st.maxWakeUs },
            { "late_2x", st.late2x },
            { "late_20x", st.late20x },
            { "max_gap_us", st.maxGapUs },
            { "dsp_load_pct", st.dspLoadPct },
            { "plan_revision", st.planRevision },
            { "latency_samples", st.latencySamples }
        };
        res.set_content(j.dump(), "application/json");
    });

    // GET /api/devices — список HW-устройств ALSA (только "hw:X,Y").
    svr->Get("/api/devices", [](const httplib::Request&, httplib::Response& res) {
        json j = { { "devices", json::array() }, { "hw", listHwDevices() } };
        res.set_header("Cache-Control", "no-store");
        res.set_content(j.dump(), "application/json");
    });

    // GET /api/device/caps?id=hw:X,Y — макс. число входных/выходных каналов.
    // Открывает устройство на миг (только когда карта свободна).
    svr->Get("/api/device/caps", [](const httplib::Request& req, httplib::Response& res) {
        const std::string id = req.has_param("id") ? req.get_param_value("id") : "";
        int inCh = -1, outCh = -1;
        if (!id.empty()) {
            inCh  = probeMaxChannels(id, /*playback=*/false);
            outCh = probeMaxChannels(id, /*playback=*/true);
        }
        json j = { { "ok", true }, { "id", id },
                   { "in_ch", inCh }, { "out_ch", outCh } };
        res.set_header("Cache-Control", "no-store");
        res.set_content(j.dump(), "application/json");
    });

    // POST /api/engine/start — открыть и запустить по параметрам.
    // Дефолт — ALSA (нативный live-путь). PipeWire только если явно задан
    // transport:"pipewire". Иначе при отсутствии PipeWire (а он часто не
    // нужен) получаем "pw_filter_connect failed: Host is down".
    svr->Post("/api/engine/start", [&session](const httplib::Request& req, httplib::Response& res) {
        TransportConfig cfg;
        cfg.transport = "alsa";
        try {
            auto j = json::parse(req.body);
            if (j.contains("transport"))  cfg.transport  = j["transport"];
            if (j.contains("in_device"))  cfg.pcmIn      = j["in_device"];
            if (j.contains("out_device")) cfg.pcmOut     = j["out_device"];
            if (j.contains("node_name"))  cfg.nodeName   = j["node_name"];
            if (j.contains("rate"))       cfg.rate       = j["rate"];
            if (j.contains("period"))     cfg.period     = j["period"];
            if (j.contains("in_ch"))      cfg.inCh       = j["in_ch"];
            if (j.contains("out_ch"))     cfg.outCh      = j["out_ch"];
        } catch (const std::exception&) {
            res.status = 400;
            res.set_content(R"({"ok":false,"error":"invalid json"})", "application/json");
            return;
        }
        // Явное HW-устройство (hw:...) — это всегда прямой ALSA.
        if (cfg.pcmOut.rfind("hw:", 0) == 0 || cfg.pcmIn.rfind("hw:", 0) == 0)
            cfg.transport = "alsa";
        // RT-привязка к изолированным ядрам — как при автозапуске (main.cpp).
        // Без неё RT-поток делит ядро с IRQ → underrun → на XR18 «звук → тишина».
        if (cfg.rtCpus.empty()) cfg.rtCpus = detectIsolatedCpus();
        std::string err;
        if (!session.openDevice(cfg, err)) {
            res.status = 400;
            json j = { { "ok", false }, { "error", err } };
            res.set_content(j.dump(), "application/json");
            return;
        }
        session.startEngine();
        res.set_content(R"({"ok":true})", "application/json");
    });

    // GET /api/spectrum?scope=master|eq&kind=strip&ch=0&slot=0
    svr->Get("/api/spectrum", [&session](const httplib::Request& req, httplib::Response& res) {
        const SpectrumAnalyzer& sa = session.spectrum();
        if (!sa.ready()) {
            res.set_content(R"({"ok":false,"error":"analyzer not available"})",
                            "application/json");
            return;
        }
        const std::string scope = req.has_param("scope") ? req.get_param_value("scope") : "master";
        bool useTap = false;
        if (scope == "eq") {
            const std::string kind = req.has_param("kind") ? req.get_param_value("kind") : "strip";
            const int ch   = req.has_param("ch")   ? std::stoi(req.get_param_value("ch"))   : -1;
            const int slot = req.has_param("slot") ? std::stoi(req.get_param_value("slot")) : -1;
            useTap = session.setSpectrumTap(kind, ch, slot);
        }

        float bins[kSpectrumBins];
        // FFT считается control-loop только при наличии подписчиков и ≤20 Гц.
        // На время REST-запроса регистрируемся и даём control-loop обновить
        // спектр (~60 мс → гарантированно ≥1 кадр), затем снимаемся.
        session.spectrumSubscribe();
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        const SpectrumTap& src = useTap ? sa.tap() : sa.master();
        const int n = src.read(bins, kSpectrumBins);
        session.spectrumUnsubscribe();
        json amps = json::array();
        for (int i = 0; i < n; ++i) amps.push_back(bins[i]);
        json r = {
            { "ok", true },
            { "scope", useTap ? "eq" : "master" },
            { "low_hz",  sa.freqLow() },
            { "high_hz", sa.freqHigh() },
            { "bins",    n },
            { "db",      std::move(amps) }
        };
        res.set_header("Cache-Control", "no-store");
        res.set_content(r.dump(), "application/json");
    });

    // POST /api/spectrum/tap {"kind":"strip","ch":2,"slot":0} — явный тап (ch=-1 — выкл).
    svr->Post("/api/spectrum/tap", [&session](const httplib::Request& req, httplib::Response& res) {
        try {
            auto j = json::parse(req.body.empty() ? "{}" : req.body);
            const std::string kind = j.value("kind", "strip");
            const int ch   = j.value("ch", -1);
            const int slot = j.value("slot", -1);
            if (ch < 0 || slot < 0) { session.clearSpectrumTap(); }
            else if (!session.setSpectrumTap(kind, ch, slot)) {
                res.status = 400;
                res.set_content(R"({"ok":false,"error":"tap target not found"})",
                                "application/json");
                return;
            }
            res.set_content(R"({"ok":true})", "application/json");
        } catch (const std::exception&) { res.status = 400; }
    });

    // POST /api/engine/stop
    svr->Post("/api/engine/stop", [&session](const httplib::Request&, httplib::Response& res) {
        session.stopEngine();
        res.set_content(R"({"ok":true})", "application/json");
    });
}

} // namespace mixg::api
