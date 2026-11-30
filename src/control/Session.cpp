#include "control/Session.h"

#include <algorithm>
#include <chrono>
#include <cstring>

namespace mixg {
namespace {

constexpr int kDefaultStrips = 2;
constexpr int kGraceBlocks   = 8;   // сколько блоков держать старый план

void initDefaultModel(EngineModel& m) {
    m.sampleRate = 48000;
    m.period     = 64;

    m.stripCount.store(kDefaultStrips);
    m.busCount.store(0);
    m.outCount.store(2);

    for (int i = 0; i < kDefaultStrips; ++i) {
        auto& s = m.strips[static_cast<size_t>(i)];
        s.active.store(1);
        s.physInput.store(i);
        s.faderDb.value.store(0.0f);
        s.pan.value.store(i == 0 ? -0.5f : 0.5f);
        s.mainSend.store(1);
        s.slotCount.store(0);
    }

    for (int o = 0; o < 2; ++o) {
        auto& out = m.outs[static_cast<size_t>(o)];
        out.physOutput.store(o);
        out.active.store(1);
        for (int e = 0; e < kMaxMatrixSrc; ++e) out.enabled[e].store(0);
    }
    m.outs[0].enabled[0].store(1);   // master L
    m.outs[1].enabled[1].store(1);   // master R

    m.master.gainDb.value.store(0.0f);
    m.master.limiterThresh.value.store(0.0f);

    m.bumpRevision();
}

} // namespace

Session::Session() {
    initDefaultModel(model_);
}

Session::~Session() {
    stopControlLoop();
    stopEngine();

    // RT остановлен — планы можно уничтожить сразу.
    deferred_.flush();
    delete live_.exchange(nullptr, std::memory_order_acq_rel);
}

bool Session::openDevice(const AlsaEngine::Config& cfg, std::string& err) {
    engine_.stop();
    engine_.close();

    model_.sampleRate = static_cast<int>(cfg.rate);
    model_.period     = static_cast<int>(cfg.period);

    if (!engine_.open(cfg, err)) return false;

    engine_.setCallback([this](const float* const* in, int nIn,
                               float* const* out, int nOut, int frames) {
        rtCallback(in, nIn, out, nOut, frames);
    });

    // Патчи по умолчанию — identity по доступным каналам.
    for (int i = 0; i < model_.stripCount.load(); ++i) {
        auto& s = model_.strips[static_cast<size_t>(i)];
        if (s.physInput.load() < 0 && i < cfg.inCh) s.physInput.store(i);
    }
    for (int o = 0; o < model_.outCount.load(); ++o) {
        auto& out = model_.outs[static_cast<size_t>(o)];
        if (out.physOutput.load() < 0 && o < cfg.outCh) out.physOutput.store(o);
    }

    if (!recompileLocked(err)) {
        engine_.close();
        return false;
    }
    return true;
}

void Session::startEngine() {
    std::string err;
    recompileLocked(err);
    emit_.store(true, std::memory_order_release);
    engine_.start();
}

void Session::stopEngine() {
    emit_.store(false, std::memory_order_release);
    engine_.stop();
    engine_.close();
}

bool Session::recompileLocked(std::string& err) {
    std::lock_guard<std::mutex> lk(pubMtx_);

    Plan* prev = live_.load(std::memory_order_acquire);
    std::unique_ptr<Plan> next = compiler_.compile(model_, prev, &err);
    if (!next) {
        if (err.empty()) err = "plan compile failed";
        return false;
    }

    // Во время компиляции RT мог пересмотреть старый план — это нормально.
    // Публикуем новый и запоминаем старый к отложенному освобождению.
    if (prev) {
        const int period = static_cast<int>(engine_.config().period);
        const int rate   = static_cast<int>(engine_.config().rate);
        deferred_.schedule(prev, kGraceBlocks, period, rate);
    }
    live_.store(next.release(), std::memory_order_release);

    dirty_.store(false, std::memory_order_release);
    return true;
}

void Session::rtCallback(const float* const* in, int nIn,
                         float* const* out, int nOut, int frames) {
    // RT-контракт: без аллокаций, блокировок и системных вызовов.
    if (!emit_.load(std::memory_order_acquire)) {
        for (int c = 0; c < nOut; ++c)
            if (out[c]) std::memset(out[c], 0, sizeof(float) * static_cast<size_t>(frames));
        return;
    }

    Plan* p = live_.load(std::memory_order_acquire);
    if (!p) {
        for (int c = 0; c < nOut; ++c)
            if (out[c]) std::memset(out[c], 0, sizeof(float) * static_cast<size_t>(frames));
        return;
    }

    if (frames <= p->maxFrames) {
        p->run(in, nIn, out, nOut, frames);
        return;
    }

    // Блок больше подготовленного — режем на части не длиннее maxFrames.
    for (int off = 0; off < frames; off += p->maxFrames) {
        const int n = std::min(p->maxFrames, frames - off);
        const float* inPart[kMaxDevIn];
        float*       outPart[kMaxDevOut];
        for (int c = 0; c < nIn && c < kMaxDevIn; ++c)
            inPart[c] = in[c] ? in[c] + off : nullptr;
        for (int c = 0; c < nOut && c < kMaxDevOut; ++c)
            outPart[c] = out[c] ? out[c] + off : nullptr;
        p->run(inPart, nIn, outPart, nOut, n);
    }
}

void Session::startControlLoop() {
    if (ctrlThread_.joinable()) return;
    ctrlQuit_.store(false);
    ctrlThread_ = std::thread([this] { controlLoop(); });
}

void Session::stopControlLoop() {
    if (!ctrlThread_.joinable()) return;
    ctrlQuit_.store(true, std::memory_order_release);
    ctrlThread_.join();
}

void Session::controlLoop() {
    using namespace std::chrono_literals;
    while (!ctrlQuit_.load(std::memory_order_acquire)) {
        if (dirty_.exchange(false, std::memory_order_acq_rel)) {
            std::string err;
            recompileLocked(err);
        }
        deferred_.collect();
        std::this_thread::sleep_for(2ms);
    }
}

Session::Status Session::status() const {
    const auto& cfg = engine_.config();
    const auto  st  = engine_.stats();
    const Plan* p   = live_.load(std::memory_order_acquire);

    Status s;
    s.running       = engine_.isRunning();
    s.deviceIn      = cfg.pcmIn;
    s.deviceOut     = cfg.pcmOut;
    s.period        = cfg.period;
    s.rate          = cfg.rate;
    s.inCh          = cfg.inCh;
    s.outCh         = cfg.outCh;
    s.xruns         = st.xruns;
    s.avgProcUs     = st.avgProcUs;
    s.maxProcUs     = st.maxProcUs;
    s.dspLoadPct    = st.dspLoadPct;
    s.planRevision  = p ? p->revision : 0;
    s.deferredPlans = deferred_.pending();
    return s;
}

} // namespace mixg
