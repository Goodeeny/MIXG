#include "control/Session.h"

#include "control/FastPath.h"
#include "control/Base64.h"

#include "clap/PluginBridge.h"

#include <algorithm>

#include <algorithm>
#include <chrono>
#include <cstring>

namespace mixg {
namespace {

constexpr int kDefaultStrips = 2;
constexpr int kGraceBlocks   = 8;   // сколько блоков держать старый план

// Переливка fast-path параметров из модели в опубликованный план.
// Используется, когда структурных изменений нет, но значения уже поменялись
// в модели (API записал туда до публикации первого плана, тест, сценарий).
void applyModelParams(const EngineModel& m, Plan& p) noexcept {
    // Снимок fast-path параметров стрипа, введённые в план.
    for (int i = 0; i < p.strips.size(); ++i) {
        auto& src = m.strips[static_cast<size_t>(i)];
        auto& dst = p.strips[i];
        dst.faderDb.store(src.faderDb.value.load(std::memory_order_relaxed),
                          std::memory_order_relaxed);
        dst.trimDb.store(src.trimDb.value.load(std::memory_order_relaxed),
                         std::memory_order_relaxed);
        dst.inputDb.store(src.inputDb.value.load(std::memory_order_relaxed),
                          std::memory_order_relaxed);
        dst.phase.store(src.phase.load(std::memory_order_relaxed) ? 1 : 0,
                        std::memory_order_relaxed);
        dst.pan.store(src.pan.value.load(std::memory_order_relaxed),
                      std::memory_order_relaxed);
        dst.mute.store(src.mute.load(std::memory_order_relaxed) ? 1 : 0,
                       std::memory_order_relaxed);
        dst.mainOn.store(src.mainSend.load(std::memory_order_relaxed) ? 1 : 0,
                         std::memory_order_relaxed);
        // Уровни посылов: только если маршрут уже есть в плане.
        for (int k = 0; k < dst.sendCount; ++k) {
            dst.sendDb[k].store(m.strips[static_cast<size_t>(i)]
                                    .sends[dst.sendBus[k]].value.load(std::memory_order_relaxed),
                                std::memory_order_relaxed);
        }
    }
    for (int b = 0; b < p.buses.size(); ++b) {
        auto& src = m.buses[static_cast<size_t>(b)];
        auto& dst = p.buses[b];
        dst.faderDb.store(src.faderDb.value.load(std::memory_order_relaxed),
                          std::memory_order_relaxed);
        dst.pan.store(src.pan.value.load(std::memory_order_relaxed),
                      std::memory_order_relaxed);
        dst.mute.store(src.mute.load(std::memory_order_relaxed) ? 1 : 0,
                       std::memory_order_relaxed);
    }
    for (int a = 0; a < p.auxes.size(); ++a) {
        auto& src = m.auxes[static_cast<size_t>(a)];
        auto& dst = p.auxes[a];
        dst.faderDb.store(src.faderDb.value.load(std::memory_order_relaxed),
                          std::memory_order_relaxed);
        dst.pan.store(src.pan.value.load(std::memory_order_relaxed),
                      std::memory_order_relaxed);
        dst.mute.store(src.mute.load(std::memory_order_relaxed) ? 1 : 0,
                       std::memory_order_relaxed);
        dst.toMaster.store(src.toMaster.load(std::memory_order_relaxed) ? 1 : 0,
                           std::memory_order_relaxed);
    }
    for (int f = 0; f < p.fx.size(); ++f) {
        auto& src = m.fx[static_cast<size_t>(f)];
        auto& dst = p.fx[f];
        dst.faderDb.store(src.faderDb.value.load(std::memory_order_relaxed),
                          std::memory_order_relaxed);
        dst.pan.store(src.pan.value.load(std::memory_order_relaxed),
                      std::memory_order_relaxed);
        dst.dryDb.store(src.dryDb.value.load(std::memory_order_relaxed),
                        std::memory_order_relaxed);
        dst.mute.store(src.mute.load(std::memory_order_relaxed) ? 1 : 0,
                       std::memory_order_relaxed);
        dst.toMaster.store(src.toMaster.load(std::memory_order_relaxed) ? 1 : 0,
                           std::memory_order_relaxed);
    }
    p.master.gainDb.store(m.master.gainDb.value.load(std::memory_order_relaxed),
                          std::memory_order_relaxed);
    p.master.pan.store(m.master.pan.value.load(std::memory_order_relaxed),
                       std::memory_order_relaxed);
    p.master.limiterThresh.store(m.master.limiterThresh.value.load(std::memory_order_relaxed),
                                 std::memory_order_relaxed);
    p.master.emergencyMute.store(m.master.emergencyMute.load(std::memory_order_relaxed) ? 1 : 0,
                                 std::memory_order_relaxed);
}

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

    // Обработчик ставим ДО open: он не зависит от устройства.
    engine_.setCallback([this](const float* const* in, int nIn,
                               float* const* out, int nOut, int frames) {
        rtCallback(in, nIn, out, nOut, frames);
    });

    // Патчи по умолчанию — identity по доступным каналам (не зависят от open).
    // Если входов больше, чем активных каналов (например 4×4), докидываем
    // каналы: каждому новому — свой физический вход. Так 4-канальный источник
    // сразу виден по всем стрипам, без ручного «добавить канал».
    {
        int need = static_cast<int>(cfg.inCh);
        if (need > kMaxStrips) need = kMaxStrips;
        int active = 0;
        for (int i = 0; i < kMaxStrips; ++i) if (model_.strips[i].active.load()) ++active;
        for (int i = 0; i < kMaxStrips && active < need; ++i) {
            auto& s = model_.strips[static_cast<size_t>(i)];
            if (s.active.load()) continue;
            s.active.store(1);
            s.name    = "CH " + std::to_string(i + 1);
            s.physInput.store(i);
            s.faderDb.value.store(0.0f);
            s.pan.value.store(0.0f);
            s.mainSend.store(1);
            s.slotCount.store(0);
            model_.stripCount.store(std::max(model_.stripCount.load(), i + 1));
            ++active;
        }
    }
    for (int i = 0; i < model_.stripCount.load(); ++i) {
        auto& s = model_.strips[static_cast<size_t>(i)];
        if (s.physInput.load() < 0 && i < cfg.inCh) s.physInput.store(i);
    }

    // Выходы: устройство может отдать больше каналов, чем есть в модели
    // (XR18 — 18 выходов). Досоздаём выходы под физканалы; master L/R
    // сажаем на первые два, остальные остаются пустыми для ROUTING.
    {
        int need = static_cast<int>(cfg.outCh);
        if (need > kMaxOuts) need = kMaxOuts;
        const int had = model_.outCount.load();
        for (int o = had; o < need; ++o) {
            auto& out = model_.outs[static_cast<size_t>(o)];
            out.physOutput.store(o);
            out.active.store(1);
            for (int e = 0; e < kMaxMatrixSrc; ++e) out.enabled[e].store(0);
        }
        model_.outCount.store(std::max(had, need));
        for (int o = 0; o < model_.outCount.load(); ++o) {
            auto& out = model_.outs[static_cast<size_t>(o)];
            if (out.physOutput.load() < 0 && o < cfg.outCh) out.physOutput.store(o);
        }
        // Master L/R — на ПОСЛЕДНИЕ два выхода (XR18: OUT17/OUT18).
        // Для стерео-карты (2 выхода) это и есть OUT1/OUT2. Причина: 18 выходов
        // XR18 заняты микрофонами/мониторами, а мастер традиционно на последних.
        const int n = model_.outCount.load();
        if (n >= 2) {
            for (int o = 0; o < n; ++o) {
                model_.outs[static_cast<size_t>(o)].enabled[0].store(0);
                model_.outs[static_cast<size_t>(o)].enabled[1].store(0);
            }
            model_.outs[static_cast<size_t>(n - 2)].enabled[0].store(1);  // master L
            model_.outs[static_cast<size_t>(n - 1)].enabled[1].store(1);  // master R
        }
    }

    const bool deviceOk = engine_.open(cfg, err);

    // План собираем в любом случае: устройство может появиться позже.
    if (!recompileLocked(err)) {
        engine_.close();
        return false;
    }
    return deviceOk;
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

    // Структура не менялась — параметры уже в атомиках опубликованного плана.
    if (prev && !recompileRequested_) {
        applyModelParams(model_, *prev);
        dirty_.store(false, std::memory_order_release);
        return true;
    }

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

    recompileRequested_ = false;
    dirty_.store(false, std::memory_order_release);
    return true;
}

void Session::rtCallback(const float* const* in, int nIn,
                         float* const* out, int nOut, int frames) {
    // RT-контракт: без аллокаций, блокировок и системных вызовов.

    // Диагностика входов (для /api/status) — пик каждого канала входа
    // ДО обработки. Позволяет отличить «нет сигнала» от «сигнал теряется».
    {
        const int nc = std::min(nIn, kMaxDevIn);
        for (int c = 0; c < nc; ++c) {
            float pk = 0.0f;
            if (in[c]) pk = peakOf(in[c], static_cast<PFrames>(frames));
            inPeak_[c] = pk;
        }
        inPeakCount_ = nc;
    }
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

Session::SlotRef Session::slotRef(const std::string& kind, int index) noexcept {
    SlotRef r;
    if (index < 0) return r;
    if (kind == "strip" && index < model_.stripCount.load()) {
        r.slots = &model_.strips[static_cast<size_t>(index)].slots;
        r.count = &model_.strips[static_cast<size_t>(index)].slotCount;
    } else if (kind == "bus" && index < model_.busCount.load()) {
        r.slots = &model_.buses[static_cast<size_t>(index)].slots;
        r.count = &model_.buses[static_cast<size_t>(index)].slotCount;
    } else if (kind == "aux" && index < model_.auxCount.load()) {
        r.slots = &model_.auxes[static_cast<size_t>(index)].slots;
        r.count = &model_.auxes[static_cast<size_t>(index)].slotCount;
    } else if (kind == "fx" && index < model_.fxCount.load()) {
        r.slots = &model_.fx[static_cast<size_t>(index)].slots;
        r.count = &model_.fx[static_cast<size_t>(index)].slotCount;
    } else if (kind == "master") {
        // У мастера один экземпляр — index всегда 0.
        r.slots = &model_.master.slots;
        r.count = &model_.master.slotCount;
    }
    return r;
}

ChainNode* Session::chainOf(const std::string& kind, int ch) noexcept {
    Plan* p = planForWrite();
    if (!p || ch < 0) return nullptr;
    if (kind == "strip" && ch < p->strips.size()) return p->strips[ch].chain;
    if (kind == "bus"   && ch < p->buses.size())  return p->buses[ch].chain;
    if (kind == "aux"   && ch < p->auxes.size())  return p->auxes[ch].chain;
    if (kind == "fx"    && ch < p->fx.size())     return p->fx[ch].chain;
    if (kind == "master")                        return p->master.chain;
    return nullptr;
}

static int chainCountOf(Plan* p, const std::string& kind, int ch) noexcept {
    if (!p || ch < 0) return 0;
    if (kind == "strip" && ch < p->strips.size()) return p->strips[ch].chainCount;
    if (kind == "bus"   && ch < p->buses.size())  return p->buses[ch].chainCount;
    if (kind == "aux"   && ch < p->auxes.size())  return p->auxes[ch].chainCount;
    if (kind == "fx"    && ch < p->fx.size())     return p->fx[ch].chainCount;
    if (kind == "master")                        return p->master.chainCount;
    return 0;
}

std::string Session::pluginStateBase64(const std::string& kind, int ch, int slot) const {
    Plan* p = live_.load(std::memory_order_acquire);
    if (!p || ch < 0 || slot < 0) return {};
    if (slot >= chainCountOf(p, kind, ch)) return {};
    ChainNode* node = const_cast<Session*>(this)->chainOf(kind, ch);
    if (!node) return {};
    clap::Instance* inst = clap::instanceOf(node[slot].state);
    if (!inst) return {};
    return toBase64(inst->saveState());
}

bool Session::setPluginStateBase64(const std::string& kind, int ch, int slot,
                                   const std::string& b64) {
    Plan* p = planForWrite();
    if (!p || ch < 0 || slot < 0 || slot >= chainCountOf(p, kind, ch)) return false;
    ChainNode* node = chainOf(kind, ch);
    if (!node) return false;
    clap::Instance* inst = clap::instanceOf(node[slot].state);
    if (!inst) return false;
    return inst->loadState(fromBase64(b64));
}

bool Session::trySetStripParam(int ch, const std::string& name, float v) noexcept {
    if (ch < 0 || ch >= model_.stripCount.load(std::memory_order_relaxed)) return false;

    // Сначала модель (истина для пересборок), затем живой план.
    StripModel& m = model_.strips[static_cast<size_t>(ch)];
    if (name == "faderDb")      m.faderDb.value.store(v, std::memory_order_relaxed);
    else if (name == "trimDb")  m.trimDb.value.store(v, std::memory_order_relaxed);
    else if (name == "inputDb") m.inputDb.value.store(v, std::memory_order_relaxed);
    else if (name == "phase")   m.phase.store(v != 0.0f ? 1 : 0, std::memory_order_relaxed);
    else if (name == "pan")     m.pan.value.store(v, std::memory_order_relaxed);
    else if (name == "mute")    m.mute.store(v != 0.0f ? 1 : 0, std::memory_order_relaxed);
    else if (name == "muteGroup") m.muteGroup.store(v < 0 ? -1 : static_cast<int>(v),
                                                    std::memory_order_relaxed);
    else if (name == "solo")    m.solo.store(v != 0.0f ? 1 : 0, std::memory_order_relaxed);
    else if (name == "mainOn")  m.mainSend.store(v != 0.0f ? 1 : 0, std::memory_order_relaxed);
    else if (name.rfind("send", 0) == 0) {
        const int b = std::atoi(name.c_str() + 4);
        // Посылы адресуют ВСЁ пространство назначений: сабгруппы, AUX, FX.
        // Раньше стоял предел kMaxBuses, и посылы в AUX/FX не попадали в
        // модель — не сохранялись в сессии и терялись при пересборке.
        if (b < 0 || b >= kMaxSends) return false;
        m.sends[b].value.store(v, std::memory_order_relaxed);
    }
    else return false;

    std::lock_guard<std::mutex> lk(paramMtx_);
    storeStripParam(live_.load(std::memory_order_acquire), ch, name, v);
    // mute/muteGroup канала влияют на всю группу — пересчёт маски.
    if (name == "mute" || name == "muteGroup") recountMuteGroups();
    return true;
}

bool Session::trySetBusParam(int bus, const std::string& name, float v) noexcept {
    if (bus < 0 || bus >= model_.busCount.load(std::memory_order_relaxed)) return false;

    BusModel& m = model_.buses[static_cast<size_t>(bus)];
    if (name == "faderDb")      m.faderDb.value.store(v, std::memory_order_relaxed);
    else if (name == "pan")     m.pan.value.store(v, std::memory_order_relaxed);
    else if (name == "mute")    m.mute.store(v != 0.0f ? 1 : 0, std::memory_order_relaxed);
    else if (name == "muteGroup") m.muteGroup.store(v < 0 ? -1 : static_cast<int>(v),
                                                    std::memory_order_relaxed);
    else if (name == "solo")    m.solo.store(v != 0.0f ? 1 : 0, std::memory_order_relaxed);
    else return false;

    std::lock_guard<std::mutex> lk(paramMtx_);
    storeBusParam(live_.load(std::memory_order_acquire), bus, name, v);
    if (name == "mute" || name == "muteGroup") recountMuteGroups();
    return true;
}

bool Session::trySetAuxParam(int aux, const std::string& name, float v) noexcept {
    if (aux < 0 || aux >= model_.auxCount.load(std::memory_order_relaxed)) return false;

    AuxModel& m = model_.auxes[static_cast<size_t>(aux)];
    if (name == "faderDb")        m.faderDb.value.store(v, std::memory_order_relaxed);
    else if (name == "pan")       m.pan.value.store(v, std::memory_order_relaxed);
    else if (name == "mute")      m.mute.store(v != 0.0f ? 1 : 0, std::memory_order_relaxed);
    else if (name == "toMaster")  m.toMaster.store(v != 0.0f ? 1 : 0, std::memory_order_relaxed);
    else return false;

    std::lock_guard<std::mutex> lk(paramMtx_);
    storeAuxParam(live_.load(std::memory_order_acquire), aux, name, v);
    return true;
}

bool Session::trySetFxParam(int fx, const std::string& name, float v) noexcept {
    if (fx < 0 || fx >= model_.fxCount.load(std::memory_order_relaxed)) return false;

    FxModel& m = model_.fx[static_cast<size_t>(fx)];
    if (name == "faderDb")        m.faderDb.value.store(v, std::memory_order_relaxed);
    else if (name == "pan")       m.pan.value.store(v, std::memory_order_relaxed);
    else if (name == "dryDb")     m.dryDb.value.store(v, std::memory_order_relaxed);
    else if (name == "mute")      m.mute.store(v != 0.0f ? 1 : 0, std::memory_order_relaxed);
    else if (name == "solo")      m.solo.store(v != 0.0f ? 1 : 0, std::memory_order_relaxed);
    else if (name == "toMaster")  m.toMaster.store(v != 0.0f ? 1 : 0, std::memory_order_relaxed);
    else return false;

    std::lock_guard<std::mutex> lk(paramMtx_);
    storeFxParam(live_.load(std::memory_order_acquire), fx, name, v);
    return true;
}

bool Session::trySetMasterParam(const std::string& name, float v) noexcept {
    if (name == "gainDb")         model_.master.gainDb.value.store(v, std::memory_order_relaxed);
    else if (name == "pan")      model_.master.pan.value.store(v, std::memory_order_relaxed);
    else if (name == "limiter")   model_.master.limiterThresh.value.store(v, std::memory_order_relaxed);
    else if (name == "emergency") model_.master.emergencyMute.store(
                                      v != 0.0f ? 1 : 0, std::memory_order_relaxed);
    else if (name == "soloMuteDb") model_.master.soloAttnDb.store(v, std::memory_order_relaxed);
    else return false;

    std::lock_guard<std::mutex> lk(paramMtx_);
    storeMasterParam(live_.load(std::memory_order_acquire), name, v);
    return true;
}

float Session::masterMeterDb() const noexcept {
    const auto& st = engine_.stats();
    (void)st;
    Plan* p = live_.load(std::memory_order_acquire);
    if (!p) return -60.0f;
    // Мастер-метр: пик masterL/masterR последнего блока.
    return p->master.masterPeakDb.load(std::memory_order_relaxed);
}

void Session::recountMuteGroups() noexcept {
    uint32_t mask = 0;
    const int ns = model_.stripCount.load(std::memory_order_relaxed);
    for (int i = 0; i < ns; ++i) {
        const auto& s = model_.strips[static_cast<size_t>(i)];
        const int g = s.muteGroup.load(std::memory_order_relaxed);
        if (g >= 0 && g < 32 && s.mute.load(std::memory_order_relaxed))
            mask |= (1u << g);
    }
    const int nb = model_.busCount.load(std::memory_order_relaxed);
    for (int i = 0; i < nb; ++i) {
        const auto& b = model_.buses[static_cast<size_t>(i)];
        const int g = b.muteGroup.load(std::memory_order_relaxed);
        if (g >= 0 && g < 32 && b.mute.load(std::memory_order_relaxed))
            mask |= (1u << g);
    }
    model_.muteGroupMask.store(mask, std::memory_order_relaxed);
    // Вызывается под paramMtx_ (из trySet*Param) — не берём его заново.
    if (Plan* p = live_.load(std::memory_order_acquire))
        p->master.muteGroupMask.store(mask, std::memory_order_relaxed);
}

void Session::clearClips() noexcept {
    std::lock_guard<std::mutex> lk(paramMtx_);
    Plan* p = live_.load(std::memory_order_acquire);
    if (!p) return;
    for (int i = 0; i < p->strips.size(); ++i) p->strips[i].clip.store(0, std::memory_order_relaxed);
    for (int i = 0; i < p->buses.size(); ++i)  p->buses[i].clip.store(0, std::memory_order_relaxed);
}

std::vector<float> Session::inputPeaks() const {
    std::vector<float> out;
    const int n = inPeakCount_.load(std::memory_order_relaxed);
    out.reserve(static_cast<size_t>(n));
    for (int c = 0; c < n; ++c)
        out.push_back(inPeak_[c].load(std::memory_order_relaxed));
    return out;
}
Session::Status Session::status() const {
    const auto& cfg = engine_.config();
    const auto  st  = engine_.stats();
    const Plan* p   = live_.load(std::memory_order_acquire);

    Status s;
    s.running       = engine_.isRunning();
    // Пустой вход означает «без захвата»: не отдаём его как устройство,
    // иначе UI подставит его обратно при следующем запуске и движок
    // попытается открыть дуплекс, который карта может не поддерживать.
    s.deviceIn      = (cfg.capture && !cfg.pcmIn.empty()) ? cfg.pcmIn : std::string();
    s.deviceOut     = cfg.pcmOut;
    s.period        = cfg.period;
    s.rate          = cfg.rate;
    s.inCh          = cfg.inCh;
    s.outCh         = cfg.outCh;
    s.xruns         = st.xruns;
    s.reconnects    = st.reconnects;
    s.deviceLost    = st.deviceLost;
    s.avgProcUs     = st.avgProcUs;
    s.maxProcUs     = st.maxProcUs;
    s.dspLoadPct    = st.dspLoadPct;
    s.planRevision  = p ? p->revision : 0;
    s.deferredPlans = deferred_.pending();
    return s;
}

} // namespace mixg
