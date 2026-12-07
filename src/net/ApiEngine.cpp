// MIX.G — HTTP-роуты движка/транспорта/спектра. Вынесено из Api::start.
#include "net/ApiEngine.h"

#include "control/Session.h"
#include "transport/TransportConfig.h"

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <string>

using json = nlohmann::json;

namespace mixg::api {

void registerEngineRoutes(httplib::Server* svr, Session& session) {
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
            { "plan_revision", st.planRevision }
        };
        res.set_content(j.dump(), "application/json");
    });

    // GET /api/devices — список устройств (управляются PipeWire).
    svr->Get("/api/devices", [](const httplib::Request&, httplib::Response& res) {
        json j = { { "devices", json::array() },
                   { "note", "devices are managed by PipeWire; use pw-cli / helvum" } };
        res.set_content(j.dump(), "application/json");
    });

    // POST /api/engine/start — открыть и запустить по параметрам.
    svr->Post("/api/engine/start", [&session](const httplib::Request& req, httplib::Response& res) {
        TransportConfig cfg;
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
        const SpectrumTap& src = useTap ? sa.tap() : sa.master();
        const int n = src.read(bins, kSpectrumBins);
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
