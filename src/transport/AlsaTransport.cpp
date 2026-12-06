// MIX.G — ALSA-транспорт: адаптер AlsaEngine → AudioTransport.
#include "transport/AlsaTransport.h"

namespace mixg {

AlsaTransport::AlsaTransport(const Config& c) : cfg_(c) {}

AlsaTransport::~AlsaTransport() {
    engine_.close();
}

bool AlsaTransport::open(std::string& err) {
    AlsaEngine::Config ec;
    ec.pcmIn   = cfg_.pcmIn.empty()  ? "default" : cfg_.pcmIn;
    ec.pcmOut  = cfg_.pcmOut.empty() ? "default" : cfg_.pcmOut;
    ec.rate    = cfg_.rate;
    ec.period  = cfg_.period;
    ec.periods = cfg_.periods;
    ec.inCh    = cfg_.inCh;
    ec.outCh   = cfg_.outCh;
    ec.capture = true;
    ec.sync    = false;   // XR18: не линкуем in/out (capture стартует сам)
    ec.direct  = cfg_.direct;
    ec.mlock   = cfg_.mlock;
    ec.rtPrio  = cfg_.rtPrio;
    ec.rtNice  = cfg_.rtNice;
    ec.rtCpus  = cfg_.rtCpus;
    ec.irqCpus = cfg_.irqCpus;

    // Callback AudioTransport == Callback AlsaEngine по сигнатуре.
    if (callback_) {
        engine_.setCallback(callback_);
    }
    return engine_.open(ec, err);
}

void AlsaTransport::close() {
    engine_.close();
}

void AlsaTransport::start() {
    // Callback мог быть установлен уже после open() — (пере)ставим.
    if (callback_) engine_.setCallback(callback_);
    engine_.start();
}

void AlsaTransport::stop() {
    engine_.stop();
}

bool AlsaTransport::isRunning() const noexcept {
    return engine_.isRunning();
}

AudioTransport::Stats AlsaTransport::stats() const noexcept {
    const AlsaEngine::Stats s = engine_.stats();
    Stats out;
    out.xruns      = s.xruns;
    out.blocks     = s.blocks;
    out.maxProcUs  = s.maxProcUs;
    out.maxWakeUs  = s.maxWakeUs;
    out.avgWakeUs  = s.avgWakeUs;
    out.avgProcUs  = s.avgProcUs;
    out.dspLoadPct = s.dspLoadPct;
    out.reconnects = s.reconnects;
    out.deviceLost = s.deviceLost;
    return out;
}

} // namespace mixg
