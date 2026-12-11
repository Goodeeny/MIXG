#include "control/Session.h"

#include "control/FastPath.h"
#include "control/Base64.h"

#include "clap/PluginBridge.h"
#include "transport/PwTransport.h"
#include "transport/AlsaTransport.h"

#include <algorithm>

#include <algorithm>
#include <chrono>
#include <cstring>

namespace mixg {
namespace {

constexpr int kDefaultStrips = 2;
constexpr int kGraceBlocks   = 8;   // сколько блоков держать старый план
// Длина кроссфейда при смене плана (в сэмплах): ~5 мс при 48к. Должна укладываться
// в grace старого плана (8 блоков × period ≈ 512 сэмплов при 48к/64).
constexpr int kCrossfadeSamples = 384;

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
            const auto& src2 = m.strips[static_cast<size_t>(i)];
            const int sb = dst.sendBus[k];
            dst.sendDb[k].store(src2.sends[sb].value.load(std::memory_order_relaxed),
                                std::memory_order_relaxed);
            // Панорама посыла — fast-path (меняется ручкой без пересборки).
            dst.sendPan[k].store(src2.sendPan[sb].value.load(std::memory_order_relaxed),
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

    // Моно-мастер (Main M/C): mode/gain/mute.
    p.monoMaster.mode.store(m.monoMaster.mode.load(std::memory_order_relaxed),
                            std::memory_order_relaxed);
    p.monoMaster.gainDb.store(m.monoMaster.gainDb.value.load(std::memory_order_relaxed),
                              std::memory_order_relaxed);
    p.monoMaster.mute.store(m.monoMaster.mute.load(std::memory_order_relaxed) ? 1 : 0,
                            std::memory_order_relaxed);

    // Параметры нативных ядер вставок — через fast-path.
    //
    // Иначе ЛЮБОЕ движение ручки (gain полосы EQ, порог гейта) шло бы
    // через полную пересборку плана: новый Equalizer с нулевым состоянием
    // на каждом шаге — в звуке это щелчки/скрип. Здесь же мы просто
    // перечитываем значения модели и отдаём их ядру в его же state.
    auto applyChainParams = [&m](const ModelArray<SlotModel, kMaxSlots>& slots,
                                 uint8_t count, ChainNode* chain, int chainCount) {
        (void)m;
        // Нативные ядра теперь получают параметры НА RT-ПОТОКЕ (ChainNode::liveVals,
        // в runChain). Здесь их не трогаем: запись desc->set с control-потока
        // гонялась с process (torn-состояние → щелчок при движении GAIN EQ).
        // CLAP-ядро параметры получает своим путём (instance->setParam).
        (void)slots; (void)count; (void)chain; (void)chainCount;
    };
#if 0
    auto applyChainParamsOld = [&m](const ModelArray<SlotModel, kMaxSlots>& slots,
                                 uint8_t count, ChainNode* chain, int chainCount) {
        const int n = std::min<int>(count, chainCount);
        for (int k = 0; k < n; ++k) {
            ChainNode& node = chain[k];
            if (!node.valid()) continue;
            const SlotModel& sm = slots[k];
            if (!node.desc || node.desc != findNativeKernel(sm.type.c_str())) continue;
            const int np = std::min<int>(sm.valueCount.load(std::memory_order_relaxed),
                                         static_cast<int>(node.desc->n_params));
            float v[kMaxKernelParams];
            for (int i = 0; i < np; ++i) v[i] = sm.values[i].value.load(std::memory_order_relaxed);
            if (np > 0) node.desc->set(node.state, v, node.bypass.load(std::memory_order_relaxed));
        }
    };
#endif

    for (int i = 0; i < p.strips.size(); ++i) {
        StripNodeState& dst = p.strips[i];
        applyChainParams(m.strips[static_cast<size_t>(i)].slots,
                         m.strips[static_cast<size_t>(i)].slotCount.load(std::memory_order_relaxed),
                         dst.chain, dst.chainCount);
    }
    for (int b = 0; b < p.buses.size(); ++b) {
        BusNodeState& dst = p.buses[b];
        applyChainParams(m.buses[static_cast<size_t>(b)].slots,
                         m.buses[static_cast<size_t>(b)].slotCount.load(std::memory_order_relaxed),
                         dst.chain, dst.chainCount);
    }
    for (int a = 0; a < p.auxes.size(); ++a) {
        AuxNodeState& dst = p.auxes[a];
        applyChainParams(m.auxes[static_cast<size_t>(a)].slots,
                         m.auxes[static_cast<size_t>(a)].slotCount.load(std::memory_order_relaxed),
                         dst.chain, dst.chainCount);
    }
    for (int f = 0; f < p.fx.size(); ++f) {
        FxNodeState& dst = p.fx[f];
        applyChainParams(m.fx[static_cast<size_t>(f)].slots,
                         m.fx[static_cast<size_t>(f)].slotCount.load(std::memory_order_relaxed),
                         dst.chain, dst.chainCount);
    }
    applyChainParams(m.master.slots,
                     m.master.slotCount.load(std::memory_order_relaxed),
                     p.master.chain, p.master.chainCount);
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
        s.pan.value.store(0.0f);          // центр — сцена стартует «по нулям»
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

bool Session::openDevice(const TransportConfig& cfg, std::string& err) {
    if (transport_) { transport_->stop(); transport_->close(); delete transport_; transport_ = nullptr; }
    tcfg_ = cfg;

    model_.sampleRate = static_cast<int>(cfg.rate);
    model_.period     = static_cast<int>(cfg.period);

    // Скретч кроссфейда при смене плана — разово, ДО старта RT (без гонки
    // за указатель). maxFrames ≤ period, поэтому хватает.
    {
        const int mf = cfg.period > 0 ? static_cast<int>(cfg.period) : 64;
        xfScratch_.reset(new float[static_cast<size_t>(kMaxDevOut) * static_cast<size_t>(mf)]());
        xfScratchFrames_ = mf;
        xfScratchOut_    = kMaxDevOut;
        xfLast_ = nullptr; xfPrev_ = nullptr; xfLeft_ = 0;
    }

    // Анализатор спектра — под частоту устройства. Неудача не фатальна:
    // без него движок работает, UI просто не получит спектр.
    spectrum_.destroy();
    spectrum_.init(model_.sampleRate);
    // Новый план — новый тап: сбросим старое состояние и снимок.
    spectrum_.tap().clear();

    // Транспорт выбирается конфигом: "pipewire" (по умолчанию) или "alsa".
    if (cfg.transport == "alsa") {
        auto* at = new AlsaTransport(AlsaTransport::Config{
            cfg.pcmIn, cfg.pcmOut, cfg.rate, cfg.period, cfg.periods,
            cfg.inCh, cfg.outCh, cfg.mlock, cfg.rtPrio, cfg.rtNice,
            cfg.rtCpus, /*irqCpus*/ std::string(), /*direct*/ true});
        transport_ = at;
    } else {
        auto* tr = new PwTransport(PwTransport::Config{
            cfg.inCh, cfg.outCh, cfg.rate, cfg.nodeName, cfg.period, cfg.periods,
            cfg.rtPrio ? cfg.rtNice : 95, cfg.rtCpus});
        transport_ = tr;
    }

    // Обработчик ставим ДО open: он не зависит от устройства.
    transport_->setCallback([this](const float* const* in, int nIn,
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
    // сажаем на последние два — ТОЛЬКО для НОВЫХ выходов, чтобы не сбрасывать
    // ручной патчинг в ROUTING при каждом рестарте движка.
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
        // Master L/R:
        //  - первый старт на реальной карте (было дефолтных 2 выхода, а карта
        //    дала больше) → переставляем master на ПОСЛЕДНИЕ два (XR18: 17/18);
        //  - повторный старт с тем же числом выходов (had==need) → НЕ трогаем,
        //    чтобы сохранить ручной патчинг из ROUTING.
        const int n = model_.outCount.load();
        if (n >= 2 && had <= 2 && need > had) {
            for (int o = 0; o < n; ++o) {
                model_.outs[static_cast<size_t>(o)].enabled[0].store(0);
                model_.outs[static_cast<size_t>(o)].enabled[1].store(0);
            }
            model_.outs[static_cast<size_t>(n - 2)].enabled[0].store(1);  // master L
            model_.outs[static_cast<size_t>(n - 1)].enabled[1].store(1);  // master R
        } else if (had == 0 && n >= 2) {
            model_.outs[static_cast<size_t>(n - 2)].enabled[0].store(1);
            model_.outs[static_cast<size_t>(n - 1)].enabled[1].store(1);
        }
    }

    const bool deviceOk = transport_->open(err);

    // План собираем в любом случае: устройство может появиться позже.
    if (!recompileLocked(err)) {
        transport_->close();
        return false;
    }
    return deviceOk;
}

void Session::startEngine() {
    std::string err;
    recompileLocked(err);
    emit_.store(true, std::memory_order_release);
    if (transport_) transport_->start();
}

void Session::stopEngine() {
    emit_.store(false, std::memory_order_release);
    if (transport_) { transport_->stop(); transport_->close(); }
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
        const int period = static_cast<int>(tcfg_.period);
        const int rate   = static_cast<int>(tcfg_.rate);
        deferred_.schedule(prev, kGraceBlocks, period, rate);
    }
    live_.store(next.release(), std::memory_order_release);

    // Пересборка создаёт новые узлы с tapSlot = -1. Восстанавливаем тап
    // спектра из control-состояния: иначе после любой пересборки (добавили
    // слот, поменяли параметры структурно) RTA эквалайзера перестаёт
    // копировать сигнал, хотя tapCh_/tapSlot_ говорят, что тап включён.
    {
        const int tch = tapCh_.load(std::memory_order_relaxed);
        const int tsl = tapSlot_.load(std::memory_order_relaxed);
        Plan* np = live_.load(std::memory_order_relaxed);
        if (np && tch >= 0 && tsl >= 0 && tch < static_cast<int>(np->strips.size())) {
            StripNodeState& ns = np->strips[static_cast<size_t>(tch)];
            if (tsl < ns.chainCount) { ns.tapSlot.store(tsl, std::memory_order_relaxed); spectrum_.tap().clear(); }
        }
    }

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

    // --- Смена плана (вставка/замена плагина и т.п.): короткий кроссфейд. ---
    // Новый план стартует с нулевым z-состоянием плагинов — на стыке без
    // кроссфейда был бы щелчок. Гасим выход старого плана и вводим новый.
    if (p != xfLast_) {
        xfPrev_ = xfLast_;
        // Фейд не длиннее grace старого плана (иначе use-after-free).
        int fade = kCrossfadeSamples;
        if (xfPrev_) {
            const int grace = kGraceBlocks * (p->period > 0 ? p->period : 64);
            if (fade > grace - p->period) fade = std::max(0, grace - p->period);
        }
        xfLeft_ = xfPrev_ ? fade : 0;
        xfLast_ = p;
    }

    // Скретч под выход старого плана (только если нужен фейд).
    const bool needFade = xfLeft_ > 0 && xfPrev_ && xfScratch_ &&
                          xfScratchOut_ >= nOut && xfScratchFrames_ >= p->maxFrames;

    if (frames <= p->maxFrames) {
        p->run(in, nIn, out, nOut, frames);
        if (needFade) crossfadeChunk(in, nIn, out, nOut, frames);
        pushSpectrum(*p, frames);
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
        if (needFade) crossfadeChunk(inPart, nIn, outPart, nOut, n);
        pushSpectrum(*p, n);
    }
}

// Кроссфейд в текущем блоке: прогнать прежний план в скретч и смешать с
// выходом нового. nOut-буферов скретча длиной maxFrames.
void Session::crossfadeChunk(const float* const* in, int nIn,
                             float* const* out, int nOut, int n) noexcept {
    if (xfLeft_ <= 0 || !xfPrev_) return;
    const int stride = xfScratchFrames_;
    // Подготовить выход прежнего плана.
    float* scr[kMaxDevOut];
    for (int c = 0; c < nOut && c < kMaxDevOut; ++c) scr[c] = xfScratch_.get() + static_cast<size_t>(c) * stride;
    xfPrev_->run(in, nIn, scr, nOut, n);
    // Микс: out = new*wn + old*wo, wo плавно 1→0 за kCrossfadeSamples.
    const float total = static_cast<float>(kCrossfadeSamples);
    int left = xfLeft_;
    for (int i = 0; i < n; ++i) {
        const float wo = left > 0 ? static_cast<float>(left) / total : 0.0f;
        const float wn = 1.0f - wo;
        if (left > 0) --left;
        for (int c = 0; c < nOut && c < kMaxDevOut; ++c) {
            if (!out[c] || !scr[c]) continue;
            out[c][i] = out[c][i] * wn + scr[c][i] * wo;
        }
    }
    xfLeft_ = left;
    if (xfLeft_ <= 0) xfPrev_ = nullptr;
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

void Session::pushSpectrum(Plan& p, int frames) noexcept {
    // Нет подписчиков спектра (UI/вкладка не открыты) — не копим вообще.
    if (spectrumSubs_.load(std::memory_order_relaxed) <= 0) return;
    if (!spectrum_.ready() || !p.masterL || !p.masterR || frames <= 0) return;
    // Моно-сумма мастер-выхода: RTA по центру панорамы.
    const int n = frames > kMaxBlock ? kMaxBlock : frames;
    float mono[kMaxBlock];
    for (int i = 0; i < n; ++i) mono[i] = 0.5f * (p.masterL[i] + p.masterR[i]);
    spectrum_.master().pushBlock(mono, n);

    // Спектр эквалайзера: сигнал ПОСЛЕ его слота. Узел-источник тапа
    // (tapBuf/tapSlot) выставляет API при открытии эквалайзера; здесь
    // только забираем готовый блок.
    const int tapCh = tapCh_.load(std::memory_order_relaxed);
    const int tapKind = tapKind_.load(std::memory_order_relaxed);
    float* tapped = nullptr;
    switch (tapKind) {
        case 1: if (tapCh >= 0 && tapCh < (int)p.strips.size()) {
                    const StripNodeState& s = p.strips[static_cast<size_t>(tapCh)];
                    if (s.tapBuf && s.tapSlot.load(std::memory_order_relaxed) >= 0) tapped = s.tapBuf;
                } break;
        case 2: if (tapCh >= 0 && tapCh < (int)p.buses.size()) {
                    const BusNodeState& s = p.buses[static_cast<size_t>(tapCh)];
                    if (s.tapBuf && s.tapSlot.load(std::memory_order_relaxed) >= 0) tapped = s.tapBuf;
                } break;
        case 3: if (tapCh >= 0 && tapCh < (int)p.auxes.size()) {
                    const AuxNodeState& s = p.auxes[static_cast<size_t>(tapCh)];
                    if (s.tapBuf && s.tapSlot.load(std::memory_order_relaxed) >= 0) tapped = s.tapBuf;
                } break;
        case 4: if (tapCh >= 0 && tapCh < (int)p.fx.size()) {
                    const FxNodeState& s = p.fx[static_cast<size_t>(tapCh)];
                    if (s.tapBuf && s.tapSlot.load(std::memory_order_relaxed) >= 0) tapped = s.tapBuf;
                } break;
        default: break;
    }
    if (tapped) spectrum_.tap().pushBlock(tapped, n);
    else if (tapCh == -2 && p.master.chainCount > 0) {
        // (мастер-тап не поддерживаем: master() уже копится выше)
    }
}

namespace {
// Снимок тапа в план: включить/выключить tapSlot у узла нужного вида.
// kindCode: 1=strip, 2=bus, 3=aux, 4=fx. slot<0 или nodeIdx<0 — снять.
void writeTapSlot(Plan* p, int kindCode, int nodeIdx, int slot) {
    if (!p || nodeIdx < 0) return;
    auto store = [slot](auto& node) {
        const bool ok = (slot >= 0 && slot < node.chainCount) || slot < 0;
        if (ok) node.tapSlot.store(slot, std::memory_order_relaxed);
    };
    switch (kindCode) {
        case 1: if (nodeIdx < static_cast<int>(p->strips.size())) store(p->strips[static_cast<size_t>(nodeIdx)]); break;
        case 2: if (nodeIdx < static_cast<int>(p->buses.size()))  store(p->buses[static_cast<size_t>(nodeIdx)]);  break;
        case 3: if (nodeIdx < static_cast<int>(p->auxes.size()))  store(p->auxes[static_cast<size_t>(nodeIdx)]);  break;
        case 4: if (nodeIdx < static_cast<int>(p->fx.size()))     store(p->fx[static_cast<size_t>(nodeIdx)]);     break;
        default: break;
    }
}
} // namespace

bool Session::setSpectrumTap(const std::string& kind, int ch, int slot) {
    if (ch < 0 || slot < 0) { clearSpectrumTap(); return true; }
    int kindCode = 0;
    if      (kind == "strip") kindCode = 1;
    else if (kind == "bus")   kindCode = 2;
    else if (kind == "aux")   kindCode = 3;
    else if (kind == "fx")    kindCode = 4;
    else { clearSpectrumTap(); return false; }   // master и прочее — через master()

    // pubMtx_ сериализует с controlLoop (recompileLocked публикует live_
    // под ним). Без лока tapSlot мог попасть в СТАРЫЙ план, который RT
    // уже не исполняет — спектр замирал, хотя API говорит «tap ок».
    std::lock_guard<std::mutex> lk(pubMtx_);
    Plan* p = live_.load(std::memory_order_acquire);
    if (!p) return false;

    // Повторный запрос того же источника — ничего не делаем (UI опрашивает
    // ~15 Гц). ВАЖНО: проверять ДО снятия старого тапа ниже, иначе
    // снимали бы свой же активный тап и не ставили его обратно.
    const int prevCh   = tapCh_.load(std::memory_order_relaxed);
    const int prevSlot = tapSlot_.load(std::memory_order_relaxed);
    const int prevKind = tapKind_.load(std::memory_order_relaxed);
    if (prevKind == kindCode && prevCh == ch && prevSlot == slot) return true;

    // Снять старый тап (любого вида) — по сохранённому tapKind_.
    writeTapSlot(p, prevKind, prevCh, -1);

    // Проверить, что у целевого узла есть такой слот.
    int count = -1;
    switch (kindCode) {
        case 1: if (ch < (int)p->strips.size()) count = p->strips[ch].chainCount; break;
        case 2: if (ch < (int)p->buses.size())  count = p->buses[ch].chainCount;  break;
        case 3: if (ch < (int)p->auxes.size())  count = p->auxes[ch].chainCount;  break;
        case 4: if (ch < (int)p->fx.size())     count = p->fx[ch].chainCount;     break;
        default: break;
    }
    if (count < 0 || slot >= count) return false;

    writeTapSlot(p, kindCode, ch, slot);

    // Смена источника — старые накопления больше не про тот сигнал.
    spectrum_.tap().clear();
    tapCh_.store(ch, std::memory_order_release);
    tapSlot_.store(slot, std::memory_order_release);
    tapKind_.store(kindCode, std::memory_order_release);
    return true;
}

void Session::clearSpectrumTap() {
    std::lock_guard<std::mutex> lk(pubMtx_);
    Plan* p = live_.load(std::memory_order_acquire);
    const int oldCh   = tapCh_.load(std::memory_order_relaxed);
    const int oldKind = tapKind_.load(std::memory_order_relaxed);
    writeTapSlot(p, oldKind, oldCh, -1);
    tapCh_.store(-1, std::memory_order_release);
    tapSlot_.store(-1, std::memory_order_release);
    tapKind_.store(0, std::memory_order_release);
    spectrum_.tap().clear();
}

void Session::applyFastPath() {
    // Чтение указателя без блокировки: план живёт всё время, пока RT его
    // использует (освобождение отложено через DeferredFree).
    if (Plan* p = live_.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> lk(paramMtx_);
        applyModelParams(model_, *p);
    }
}

void Session::controlLoop() {
    using namespace std::chrono_literals;
    while (!ctrlQuit_.load(std::memory_order_acquire)) {
        if (dirty_.exchange(false, std::memory_order_acq_rel)) {
            std::string err;
            recompileLocked(err);
        }
        deferred_.collect();
        // FFT — вне RT, и ТОЛЬКО когда есть подписчик спектра, не чаще ~20 Гц.
        // Раньше считали ~500 Гц постоянно (каждый цикл) — зря грузили CPU.
        if (spectrumSubs_.load(std::memory_order_relaxed) > 0) {
            const auto now = std::chrono::steady_clock::now();
            if (now - lastFft_ >= std::chrono::milliseconds(50)) {
                lastFft_ = now;
                spectrum_.master().update();
                spectrum_.tap().update();
            }
        }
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
    } else if (kind == "monomaster") {
        r.slots = &model_.monoMaster.slots;
        r.count = &model_.monoMaster.slotCount;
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
    if (kind == "monomaster")                    return p->monoMaster.mono ? p->monoMaster.chain : nullptr;
    return nullptr;
}

static int chainCountOf(Plan* p, const std::string& kind, int ch) noexcept {
    if (!p || ch < 0) return 0;
    if (kind == "strip" && ch < p->strips.size()) return p->strips[ch].chainCount;
    if (kind == "bus"   && ch < p->buses.size())  return p->buses[ch].chainCount;
    if (kind == "aux"   && ch < p->auxes.size())  return p->auxes[ch].chainCount;
    if (kind == "fx"    && ch < p->fx.size())     return p->fx[ch].chainCount;
    if (kind == "master")                        return p->master.chainCount;
    if (kind == "monomaster")                    return p->monoMaster.chainCount;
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

bool Session::trySetMonoMasterParam(const std::string& name, float v) noexcept {
    if (name == "mode")         model_.monoMaster.mode.store(
                                    static_cast<int>(v + 0.5f), std::memory_order_relaxed);
    else if (name == "gainDb")  model_.monoMaster.gainDb.value.store(v, std::memory_order_relaxed);
    else if (name == "mute")    model_.monoMaster.mute.store(v != 0.0f ? 1 : 0, std::memory_order_relaxed);
    else return false;

    std::lock_guard<std::mutex> lk(paramMtx_);
    storeMonoMasterParam(live_.load(std::memory_order_acquire), name, v);
    return true;
}

float Session::masterMeterDb() const noexcept {
    Plan* p = live_.load(std::memory_order_acquire);
    if (!p) return -60.0f;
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
    const TransportConfig& cfg = tcfg_;
    const AudioTransport::Stats st = transport_ ? transport_->stats() : AudioTransport::Stats{};
    const Plan* p   = live_.load(std::memory_order_acquire);

    Status s;
    // «Живой» только если транспорт реально играет И устройство не потеряно.
    // start() выставляет running даже при неудачном openPcm (deviceLost=true,
    // стале device_out) — без этой проверки UI решал бы, что звук идёт.
    s.running = transport_ && transport_->isRunning() && !st.deviceLost;
    // Для PipeWire устройствами владеет граф: у нас нет «имени PCM».
    // Отдаём имя узла, чтобы UI показал, к чему подключён движок.
    if (cfg.transport == "pipewire") {
        s.deviceIn  = cfg.nodeName + " (in)";
        s.deviceOut = cfg.nodeName + " (out)";
    } else {
        s.deviceIn  = (!cfg.pcmIn.empty()) ? cfg.pcmIn : std::string();
        s.deviceOut = cfg.pcmOut;
    }
    s.period        = cfg.period;
    s.rate          = cfg.rate;
    s.inCh          = cfg.inCh;
    s.outCh         = cfg.outCh;
    s.xruns         = st.xruns;
    s.reconnects    = st.reconnects;
    s.deviceLost    = st.deviceLost;
    s.avgProcUs     = st.avgProcUs;
    s.maxProcUs     = st.maxProcUs;
    s.avgWakeUs     = st.avgWakeUs;
    s.maxWakeUs     = st.maxWakeUs;
    s.late2x        = 0;
    s.late20x       = 0;
    s.maxGapUs      = 0;
    s.dspLoadPct    = st.dspLoadPct;
    s.planRevision  = p ? p->revision : 0;
    s.deferredPlans = deferred_.pending();
    return s;
}

} // namespace mixg
