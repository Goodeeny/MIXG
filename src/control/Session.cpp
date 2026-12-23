#include "control/Session.h"

#include "control/FastPath.h"
#include "control/Base64.h"

#include "clap/PluginBridge.h"
#include "plan/KernelRegistry.h"
#include "transport/PwTransport.h"
#include "transport/AlsaTransport.h"

#include <algorithm>

#include <algorithm>
#include <chrono>
#include <cstring>

#if defined(MIXG_HAVE_ALSA)
#include <alsa/asoundlib.h>
#endif

namespace mixg {
namespace {

// Максимум каналов PCM карты (capture/playback). -1 — недоступно.
int probePcmChannels(const std::string& pcm, bool playback) {
#if defined(MIXG_HAVE_ALSA)
    if (pcm.empty()) return -1;
    snd_pcm_t* pcmH = nullptr;
    const auto stream = playback ? SND_PCM_STREAM_PLAYBACK : SND_PCM_STREAM_CAPTURE;
    if (snd_pcm_open(&pcmH, pcm.c_str(), stream, SND_PCM_NONBLOCK) < 0) return -1;
    int r = -1;
    snd_pcm_hw_params_t* hwp = nullptr;
    snd_pcm_hw_params_alloca(&hwp);
    if (snd_pcm_hw_params_any(pcmH, hwp) >= 0) {
        unsigned mc = 0;
        if (snd_pcm_hw_params_get_channels_max(hwp, &mc) >= 0) r = static_cast<int>(mc);
    }
    snd_pcm_close(pcmH);
    return r;
#else
    (void)pcm; (void)playback; return -1;
#endif
}

constexpr int kDefaultStrips = 2;
// Длина кроссфейда при пересборке плана — в миллисекундах (кроссфейд вводится
// и по времени, а не только по блокам/сэмплам: период и частота разные).
// 60 мс — новый план (его плагины стартуют с нулевого z-состояния) успевает
// плавно догнать старый без «обрыва хвоста» и без скачка усиления.
constexpr int kCrossfadeMs = 60;
// Сколько блоков держать старый план (grace) — в МИЛЛИСЕКУНДАХ через период.
// Нужно с запасом к кроссфейду + задержка удаления DeferredFree.
constexpr int kGraceMs = 500;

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
        // Мьют-группа — fast-path: назначение в группу не пересобирает план,
        // а stripTargets читает именно УЗЕЛ ПЛАНА (muteGroup).
        dst.muteGroup.store(src.muteGroup.load(std::memory_order_relaxed),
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
        dst.muteGroup.store(src.muteGroup.load(std::memory_order_relaxed),
                            std::memory_order_relaxed);
        // Посылы шины в AUX — fast-path (только если ветка есть в плане).
        for (int k = 0; k < dst.sendCount; ++k) {
            const int sb = dst.sendBus[k];
            dst.sendDb[k].store(src.sends[sb].value.load(std::memory_order_relaxed),
                                std::memory_order_relaxed);
            dst.sendPan[k].store(src.sendPan[sb].value.load(std::memory_order_relaxed),
                                 std::memory_order_relaxed);
        }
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
        dst.muteGroup.store(src.muteGroup.load(std::memory_order_relaxed),
                            std::memory_order_relaxed);
        dst.postMaster.store(src.postMaster.load(std::memory_order_relaxed) ? 1 : 0,
                             std::memory_order_relaxed);
        dst.matrixSrc.store(src.matrixSrc.load(std::memory_order_relaxed),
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
        dst.muteGroup.store(src.muteGroup.load(std::memory_order_relaxed),
                            std::memory_order_relaxed);
        dst.toMaster.store(src.toMaster.load(std::memory_order_relaxed) ? 1 : 0,
                           std::memory_order_relaxed);
        // Посылы FX в AUX — fast-path.
        for (int k = 0; k < dst.sendCount; ++k) {
            const int sb = dst.sendBus[k];
            dst.sendDb[k].store(src.sends[sb].value.load(std::memory_order_relaxed),
                                std::memory_order_relaxed);
            dst.sendPan[k].store(src.sendPan[sb].value.load(std::memory_order_relaxed),
                                 std::memory_order_relaxed);
        }
    }
    p.master.gainDb.store(m.master.gainDb.value.load(std::memory_order_relaxed),
                          std::memory_order_relaxed);
    p.master.pan.store(m.master.pan.value.load(std::memory_order_relaxed),
                       std::memory_order_relaxed);
    p.master.limiterThresh.store(m.master.limiterThresh.value.load(std::memory_order_relaxed),
                                 std::memory_order_relaxed);
    p.master.emergencyMute.store(m.master.emergencyMute.load(std::memory_order_relaxed) ? 1 : 0,
                                 std::memory_order_relaxed);
    // MUTEGROUP: итоговая маска (mute участников | явные toggle).
    // applyModelParams идёт на каждом тике control-loop: без этой записи
    // маска в живом плане могла остаться прежней (mute/muteGroup или
    // muteGroupN до/после пересборки).
    p.master.muteGroupMask.store(
        m.muteGroupMask.load(std::memory_order_relaxed) |
        m.muteGroupToggle.load(std::memory_order_relaxed),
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

    // ПУСТАЯ модель: каналы/шины/выходы создаёт пользователь.
    // Железо (карта) открывается с максимумом каналов, но модель 0×0.
    m.stripCount.store(0);
    m.busCount.store(0);
    m.outCount.store(0);

    m.master.gainDb.value.store(0.0f);
    m.master.limiterThresh.value.store(0.0f);

    m.bumpRevision();
}

} // namespace

Session::Session() {
    initDefaultModel(model_);
}

// Текущий патчинг каналов файла: для каждого канала k — какой strip
// слушает виртуальный вход kPlayerInBase + k:
//   stripId (моно: input) | -2 (стерео-канал: input_r = base+k) | -1 (не назначен).
std::vector<int> Session::currentPlayerPatchOf() const {
    const int n = std::max(0, player_.channels());
    std::vector<int> patch(static_cast<size_t>(n), -1);
    const int base = kPlayerInBase;
    for (int i = 0; i < model_.stripCount.load(std::memory_order_relaxed); ++i) {
        const StripModel& st = model_.strips[static_cast<size_t>(i)];
        const int inp = st.physInput.load(std::memory_order_relaxed);
        const int inpR = st.physInputR.load(std::memory_order_relaxed);
        const bool stereo = st.stereo.load(std::memory_order_relaxed) != 0;
        if (inp >= base && inp < base + n)
            patch[static_cast<size_t>(inp - base)] = i;
        if (stereo && inpR >= base && inpR < base + n)
            patch[static_cast<size_t>(inpR - base)] = -2;
        if (stereo && inpR < 0 && inp >= base && inp < base + n - 1)
            patch[static_cast<size_t>(inp - base + 1)] = -2;   // авто: R = input+1
    }
    return patch;
}

// Применить сохранённый патчинг текущего трека к модели (если есть и
// отличается от текущего состояния). true — модель изменилась.
bool Session::restorePlayerPatch() {
    const std::string path = player_.name();
    if (path.empty()) return false;
    std::vector<int> saved;
    if (!player_.trackPatchForPath(path, saved)) return false;
    if (saved.empty()) return false;
    const std::vector<int> cur = currentPlayerPatchOf();
    if (cur == saved) return false;
    const int base = kPlayerInBase;
    const int chan = static_cast<int>(saved.size());
    bool changed = false;
    // Снять все виртуальные входы плеера со стрипов.
    for (int i = 0; i < model_.stripCount.load(std::memory_order_relaxed); ++i) {
        StripModel& st = model_.strips[static_cast<size_t>(i)];
        const int inp = st.physInput.load(std::memory_order_relaxed);
        const int inpR = st.physInputR.load(std::memory_order_relaxed);
        const bool isPl = (inp >= base && inp < base + chan) || (inpR >= base && inpR < base + chan);
        if (isPl) {
            st.physInput.store(-1, std::memory_order_relaxed);
            st.physInputR.store(-1, std::memory_order_relaxed);
            changed = true;
        }
    }
    // Назначить по сохранённому патчингу.
    for (int k = 0; k < chan; ++k) {
        const int target = saved[static_cast<size_t>(k)];
        if (target < 0) continue;
        if (target == -2) continue;   // правый вход стерео-канала — через L (k-1)
        if (target >= model_.stripCount.load(std::memory_order_relaxed)) continue;
        StripModel& st = model_.strips[static_cast<size_t>(target)];
        st.physInput.store(base + k, std::memory_order_relaxed);
        if (st.stereo.load(std::memory_order_relaxed) &&
            k + 1 < chan && saved[static_cast<size_t>(k + 1)] == -2)
            st.physInputR.store(base + k + 1, std::memory_order_relaxed);
        else
            st.physInputR.store(-1, std::memory_order_relaxed);
        changed = true;
    }
    if (changed) {
        model_.bumpRevision();
        requestRecompile();
    }
    return changed;
}

// Control-loop: если текущий трек плеера сменился (в т.ч. бесшовный
// авто-переход), поднять сохранённый патчинг трека в модель и пересобрать план.
void Session::restorePlayerPatchIfTrackChanged() {
    const int idx = player_.currentIndex();
    const std::string path = player_.name();
    if (idx == lastPatchIdx_ && path == lastPatchPath_) return;
    lastPatchIdx_ = idx;
    lastPatchPath_ = path;
    if (path.empty()) return;
    // Микшер каналов файла (gain/mute/solo) — индивидуально для трека.
    // Применяется атомиками прямо в RT-пути (без пересборки плана).
    player_.applyTrackStateForPath(path);
    restorePlayerPatch();
}

Session::~Session() {
    stopControlLoop();
    stopEngine();

    // RT остановлен — планы можно уничтожить сразу.
    deferred_.flush();
    delete live_.exchange(nullptr, std::memory_order_acq_rel);
}

bool Session::openDevice(const TransportConfig& cfgIn, std::string& err) {
    if (transport_) { transport_->stop(); transport_->close(); delete transport_; transport_ = nullptr; }
    // Каналы задаёт карта: если inCh/outCh не заданы (<=0) — определяем по
    // устройству (channels_max). Устройство может быть любое.
    TransportConfig cfg = cfgIn;
    if (cfg.inCh <= 0)  { const int c = probePcmChannels(cfg.pcmIn,  false); cfg.inCh  = c > 0 ? c : 2; }
    if (cfg.outCh <= 0) { const int c = probePcmChannels(cfg.pcmOut, true);  cfg.outCh = c > 0 ? c : 2; }
    tcfg_ = cfg;

    model_.sampleRate = static_cast<int>(cfg.rate);
    model_.period     = static_cast<int>(cfg.period);
    player_.setEngineRate(model_.sampleRate);

    // Скретч кроссфейда при смене плана — разово, ДО старта RT (без гонки
    // за указатель). maxFrames ≤ period, поэтому хватает.
    {
        const int mf = cfg.period > 0 ? static_cast<int>(cfg.period) : 64;
        xfScratch_.reset(new float[static_cast<size_t>(kMaxDevOut) * static_cast<size_t>(mf)]());
        xfScratchFrames_ = mf;
        xfScratchOut_    = kMaxDevOut;
        xfLast_ = nullptr; xfPrev_ = nullptr; xfPending_ = nullptr; xfLeft_ = 0; xfTotal_ = 1;
    }
    // Входы RT: массив указателей (устройство + виртуальные входы плеера)
    // и скретч под каналы плеера (на блок движка; при больших блоках — частями).
    {
        const int mf = cfg.period > 0 ? static_cast<int>(cfg.period) : 64;
        maxPlayerFrames_ = mf > 0 ? mf : 64;
        plBuf_.reset(new float[static_cast<size_t>(kPlayerMaxChannels) *
                               static_cast<size_t>(maxPlayerFrames_)]());
        inAll_.assign(static_cast<size_t>(kPlayerInLimit), nullptr);
        inPart_.assign(static_cast<size_t>(kPlayerInLimit), nullptr);
    }

    // Анализатор спектра — под частоту устройства. Неудача не фатальна:
    // без него движок работает, UI просто не получит спектр.
    spectrum_.destroy();
    spectrum_.init(model_.sampleRate);
    // Новый план — новый тап: сбросим старое состояние и снимок.
    spectrum_.tap().clear();

    // Транспорт выбирается конфигом: "alsa" или "pipewire" (если собран).
#ifdef MIXG_HAVE_PIPEWIRE
    if (cfg.transport != "alsa") {
        auto* tr = new PwTransport(PwTransport::Config{
            cfg.inCh, cfg.outCh, cfg.rate, cfg.nodeName, cfg.period, cfg.periods,
            cfg.rtPrio ? cfg.rtNice : 95, cfg.rtCpus});
        transport_ = tr;
    } else
#endif
    {
        auto* at = new AlsaTransport(AlsaTransport::Config{
            cfg.pcmIn, cfg.pcmOut, cfg.rate, cfg.period, cfg.periods,
            cfg.inCh, cfg.outCh, cfg.mlock, cfg.rtPrio, cfg.rtNice,
            cfg.rtCpus, /*irqCpus*/ std::string(), /*direct*/ true});
        transport_ = at;
    }

    // Обработчик ставим ДО open: он не зависит от устройства.
    transport_->setCallback([this](const float* const* in, int nIn,
                               float* const* out, int nOut, int frames) {
        rtCallback(in, nIn, out, nOut, frames);
    });

    const bool deviceOk = transport_->open(err);

    // Физические выходы под каналы карты: если модель пустая (0 выходов),
    // создаём outCount = число выходов устройства. БЕЗ автопатчинга (master
    // пользователь роутит сам в ROUTING). Не трогаем, если выходы уже есть
    // (сохранённая сессия/ручной патч) — иначе сбрасывали бы раскладку.
    if (model_.outCount.load(std::memory_order_relaxed) == 0 && cfg.outCh > 0) {
        int need = static_cast<int>(cfg.outCh);
        if (need > kMaxOuts) need = kMaxOuts;
        for (int o = 0; o < need; ++o) {
            auto& out = model_.outs[static_cast<size_t>(o)];
            out.physOutput.store(o, std::memory_order_relaxed);
            out.active.store(1, std::memory_order_relaxed);
            for (int e = 0; e < kMaxOutSrc; ++e) out.enabled[e].store(0, std::memory_order_relaxed);
        }
        model_.outCount.store(need, std::memory_order_relaxed);
        model_.bumpRevision();
    }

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
        const int period = static_cast<int>(tcfg_.period > 0 ? tcfg_.period : 64);
        const int rate   = static_cast<int>(tcfg_.rate > 0 ? tcfg_.rate : 48000);
        // DeferredFree считает grace = 2 * blocks * period / rate.
        // blocks для kGraceMs: (kGraceMs/1000)*rate / (2*period).
        int graceBlocks = static_cast<int>((static_cast<double>(kGraceMs) / 1000.0) * rate /
                                           (2.0 * period) + 0.5);
        if (graceBlocks < 8) graceBlocks = 8;
        deferred_.schedule(prev, graceBlocks, period, rate);
    }
    live_.store(next.release(), std::memory_order_release);

    // Пересборка создаёт новые узлы с tapSlot = -1. Восстанавливаем тап
    // спектра из control-состояния (иначе после пересборки RTA замирал).
    // tapSlot_ хранит МОДЕЛЬНЫЙ слот — переводим в позицию chain.
    {
        const int tch = tapCh_.load(std::memory_order_relaxed);
        const int tsl = tapSlot_.load(std::memory_order_relaxed);
        const int tkind = tapKind_.load(std::memory_order_relaxed);
        Plan* np = live_.load(std::memory_order_relaxed);
        if (np && tch >= 0 && tsl >= 0 && tkind >= 1 && tkind <= 4) {
            const char* kk = (tkind == 1) ? "strip" : (tkind == 2) ? "bus"
                           : (tkind == 3) ? "aux"   : "fx";
            const int pos = chainIndexForSlot(kk, tch, tsl);
            if (pos >= 0) {
                switch (tkind) {
                    case 1: if (tch < (int)np->strips.size() && pos < np->strips[tch].chainCount)
                                np->strips[tch].tapSlot.store(pos, std::memory_order_relaxed); break;
                    case 2: if (tch < (int)np->buses.size() && pos < np->buses[tch].chainCount)
                                np->buses[tch].tapSlot.store(pos, std::memory_order_relaxed); break;
                    case 3: if (tch < (int)np->auxes.size() && pos < np->auxes[tch].chainCount)
                                np->auxes[tch].tapSlot.store(pos, std::memory_order_relaxed); break;
                    case 4: if (tch < (int)np->fx.size() && pos < np->fx[tch].chainCount)
                                np->fx[tch].tapSlot.store(pos, std::memory_order_relaxed); break;
                    default: break;
                }
                spectrum_.tap().clear();
            }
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
    // Если пересборка пришла посреди фейда — не рубим его: запоминаем новый
    // план как «ожидающий», пусть текущий фейд доиграет, потом начнём новый.
    if (p != xfLast_) {
        if (xfLeft_ > 0 && xfPrev_) {
            xfPending_ = p;   // доиграем текущий фейд с завершённым xfLast_
        } else {
            xfPrev_ = xfLast_;
            // Фейд — по времени (мс) с учётом частоты движка.
            const int rate = (p->sampleRate > 0) ? p->sampleRate : 48000;
            int fade = static_cast<int>(static_cast<double>(kCrossfadeMs) / 1000.0 * rate + 0.5);
            // Фейд должен уложиться в grace старого плана (иначе use-after-free).
            if (xfPrev_) {
                const int grace = static_cast<int>((static_cast<double>(kGraceMs) / 1000.0) * rate);
                const int per = (p->period > 0) ? p->period : 64;
                if (fade > grace - per) fade = std::max(0, grace - per);
            }
            xfLeft_ = xfPrev_ ? fade : 0;
            xfTotal_ = std::max(1, fade);
            xfLast_ = p;
        }
    }

    // План, который реально исполняется сейчас: если идёт фейд и пришёл
    // новый план, доигрываем старый (xfLast_) до конца фейда, новый — в очереди.
    Plan* runP = (xfLeft_ > 0 && xfPrev_ && xfPending_) ? xfLast_ : p;

    // Скретч под выход старого плана (только если нужен фейд).
    const bool needFade = xfLeft_ > 0 && xfPrev_ && xfScratch_ &&
                          xfScratchOut_ >= nOut && xfScratchFrames_ >= runP->maxFrames;

    // Скетч входов: устройство [0..nIn-1] + каналы плеера [kPlayerInBase..].
    if (frames <= runP->maxFrames) {
        const int nInAll = buildInputs(in, nIn, frames, inAll_);
        runP->run(inAll_.data(), nInAll, out, nOut, frames);
        if (needFade) crossfadeChunk(inAll_.data(), nInAll, out, nOut, frames);
        recordBlock(*runP, inAll_.data(), nInAll, frames);
        pushSpectrum(*runP, frames);
        startPendingFade();
        return;
    }

    // Блок больше подготовленного — режем на части не длиннее maxFrames.
    // Плеер декодируется в plBuf_ (control-alloc) на весь блок; в inPart[]
    // для части — смещённые указатели на его каналы.
    {
        const int total = frames <= maxPlayerFrames_ ? frames : maxPlayerFrames_;
        const int nInAll = buildInputs(in, nIn, total, inAll_);
        for (int off = 0; off < frames; off += runP->maxFrames) {
            const int n = std::min(runP->maxFrames, frames - off);
            for (int c = 0; c < nInAll; ++c) {
                const float* src = inAll_[c];
                if (!src || off >= total) { inPart_[c] = nullptr; continue; }
                inPart_[c] = src + off;   // устройство и плеер — оба лежат в своих буферах [0..total)
            }
            float* outPart[kMaxDevOut];
            for (int c = 0; c < nOut && c < kMaxDevOut; ++c)
                outPart[c] = out[c] ? out[c] + off : nullptr;
            runP->run(inPart_.data(), nInAll, outPart, nOut, n);
            if (needFade) crossfadeChunk(inPart_.data(), nInAll, outPart, nOut, n);
            recordBlock(*runP, inPart_.data(), nInAll, n);
            pushSpectrum(*runP, n);
        }
    }
    startPendingFade();
}

// Входы для Plan::run: каналы устройства [0..nIn-1] + виртуальные входы
// плеера (kPlayerInBase + c). Пишет указатели в dst, возвращает их число.
// RT-safe: plBuf_/dst — предвыделенные (control-alloc), без аллокаций.
int Session::buildInputs(const float* const* devIn, int nIn, int frames,
                         std::vector<const float*>& dst) noexcept {
    int n = std::min(nIn, kMaxDevIn);
    for (int c = 0; c < n; ++c) dst[static_cast<size_t>(c)] = devIn[c];
    // Остальное — по построению nullptr: обнуляем лишь то, что могло остаться
    // с прошлого блока (указатели на старый ввод устройства).
    for (int c = n; c < kPlayerInLimit && c < static_cast<int>(dst.size()); ++c) dst[static_cast<size_t>(c)] = nullptr;
    const int ch = player_.channels();
    if (player_.playing() && ch > 0 && plBuf_ && frames > 0 && frames <= maxPlayerFrames_) {
        float* pdst[kPlayerMaxChannels];
        for (int c = 0; c < kPlayerMaxChannels; ++c)
            pdst[c] = plBuf_.get() + static_cast<size_t>(c) * static_cast<size_t>(maxPlayerFrames_);
        player_.render(frames, pdst, kPlayerMaxChannels);
        const int cnt = std::min(ch, kPlayerMaxChannels);
        for (int c = 0; c < cnt; ++c) {
            const int idx = kPlayerInBase + c;
            dst[static_cast<size_t>(idx)] = pdst[c];
            if (idx + 1 > n) n = idx + 1;
        }
    }
    return n;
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
    // Микс: out = new*wn + old*wo, wo плавно 1→0 за xfTotal_ (фейд по времени).
    // Равномощная кривая (cos/sin): сумма мощностей постоянна — без провала
    // уровня в середине фейда.
    const float total = static_cast<float>(xfTotal_ > 0 ? xfTotal_ : 1);
    int left = xfLeft_;
    for (int i = 0; i < n; ++i) {
        // p = 0..1 — доля пройденного фейда (left: total → 0).
        // Сигналы сильнокоррелированы (тот же источник) → линейный фейд
        // (wn + wo = 1). S-кривая (smoothstep) даёт плавные края: ни склейки
        // на старте (p=0, wo=1), ни скачка на конце (p=1, wn=1).
        const float p = left > 0 ? 1.0f - static_cast<float>(left) / total : 1.0f;
        const float s = p * p * (3.0f - 2.0f * p); // smoothstep(0..1)
        const float wo = 1.0f - s;                  // старое: 1 → 0
        const float wn = s;                         // новое: 0 → 1
        if (left > 0) --left;
        for (int c = 0; c < nOut && c < kMaxDevOut; ++c) {
            if (!out[c] || !scr[c]) continue;
            out[c][i] = out[c][i] * wn + scr[c][i] * wo;
        }
    }
    xfLeft_ = left;
    if (xfLeft_ <= 0) xfPrev_ = nullptr;
}

// Начать новый фейд, если во время предыдущего пришёл ещё один план.
void Session::startPendingFade() noexcept {
    if (xfLeft_ > 0 || !xfPending_) return;
    Plan* np = xfPending_;
    xfPending_ = nullptr;
    if (np == xfLast_) return;
    xfPrev_ = xfLast_;
    const int rate = (np->sampleRate > 0) ? np->sampleRate : 48000;
    int fade = static_cast<int>(static_cast<double>(kCrossfadeMs) / 1000.0 * rate + 0.5);
    if (xfPrev_) {
        const int grace = static_cast<int>((static_cast<double>(kGraceMs) / 1000.0) * rate);
        const int per = (np->period > 0) ? np->period : 64;
        if (fade > grace - per) fade = std::max(0, grace - per);
    }
    xfLeft_ = xfPrev_ ? fade : 0;
    xfTotal_ = std::max(1, fade);
    xfLast_ = np;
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

void Session::recorderSyncCodes() {
    // Control-поток: копируем коды источников в фиксированный массив и
    // публикуем число (release). Вызывать ДО start() записи (когда RT ещё
    // не читает) или когда запись остановлена.
    const int n = recorder_.sourceCodesInto(recCodesArr_, kMaxRecChans);
    recCodesCount_.store(n, std::memory_order_release);
}

void Session::recordBlock(const Plan& p, const float* const* in, int nIn, int frames) noexcept {
    // RT-контракт: без аллокаций/блокировок. Буферы источников берутся из
    // уже посчитанного плана: masterL/R (после мастер-цепи, гейна, панорамы,
    // лимитера), busL/R (после фейдера), fxL/R — до выходной матрицы.
    // Каналы: IN (сырой вход карты), PRE (после trim+плагинов, до фейдера),
    // POST (после фейдера+панорамы). AUX в запись не входит.
    if (!recorder_.rtActive() || frames <= 0) return;
    // Коды источников — копия в RT-буфере (без мьютекса): держим статический
    // снапшот в Session (control-поток обновляет его до старта записи).
    const int nCh = recCodesCount_.load(std::memory_order_acquire);
    if (nCh <= 0 || nCh > kMaxRecChans) return;
    const float* chans[kMaxRecChans];
    for (int i = 0; i < nCh; ++i) {
        const int code = recCodesArr_[i];
        const float* buf = nullptr;
        if (code == kRecMasterL) buf = p.masterL;
        else if (code == kRecMasterR) buf = p.masterR;
        else if (code >= kRecBusBase && code < kRecBusBase + 2 * kMaxBuses) {
            const int b = (code - kRecBusBase) / 2;
            const bool right = ((code - kRecBusBase) & 1) != 0;
            if (b >= 0 && b < static_cast<int>(p.buses.size()))
                buf = right ? p.buses[static_cast<size_t>(b)].busR : p.buses[static_cast<size_t>(b)].busL;
        } else if (code >= kRecFxBase && code < kRecFxBase + 2 * kMaxFx) {
            const int f = (code - kRecFxBase) / 2;
            const bool right = ((code - kRecFxBase) & 1) != 0;
            if (f >= 0 && f < static_cast<int>(p.fx.size()))
                buf = right ? p.fx[static_cast<size_t>(f)].fxR : p.fx[static_cast<size_t>(f)].fxL;
        } else if (code >= kRecChInBase && code < kRecChInBase + 2 * kMaxStrips) {
            // IN: сырой вход карты (до inputDb/trim/плагинов).
            const int c = (code - kRecChInBase) / 2;
            const bool right = ((code - kRecChInBase) & 1) != 0;
            if (c >= 0 && c < static_cast<int>(p.strips.size())) {
                const StripNodeState& s = p.strips[static_cast<size_t>(c)];
                const int idx = right ? s.physInputR : s.physInput;
                if (idx >= 0 && idx < nIn && in) buf = in[idx];
            }
        } else if (code >= kRecChPreBase && code < kRecChPreBase + 2 * kMaxStrips) {
            // PRE: после trim+плагинов (и PDC), ДО фейдера (снимок recPre).
            const int c = (code - kRecChPreBase) / 2;
            const bool right = ((code - kRecChPreBase) & 1) != 0;
            if (c >= 0 && c < static_cast<int>(p.strips.size())) {
                const StripNodeState& s = p.strips[static_cast<size_t>(c)];
                // Какой путь реально прошёл сталк: стерео только если второй вход
                // есть в этом блоке (иначе runStrip работает по моно-пути).
                const bool inR = s.physInputR >= 0 && s.physInputR < nIn && in && in[s.physInputR];
                const bool stereo = s.stereo.load(std::memory_order_relaxed) != 0 && inR;
                if (stereo) buf = right ? s.recPreR : s.recPreL;
                else buf = s.recPreMono;
            }
        } else if (code >= kRecChPostBase && code < kRecChPostBase + 2 * kMaxStrips) {
            // POST: после фейдера (и панорамы для стерео).
            const int c = (code - kRecChPostBase) / 2;
            const bool right = ((code - kRecChPostBase) & 1) != 0;
            if (c >= 0 && c < static_cast<int>(p.strips.size())) {
                const StripNodeState& s = p.strips[static_cast<size_t>(c)];
                const bool inR = s.physInputR >= 0 && s.physInputR < nIn && in && in[s.physInputR];
                const bool stereo = s.stereo.load(std::memory_order_relaxed) != 0 && inR;
                if (stereo) buf = right ? s.postR : s.postL;
                else buf = s.postMono;
            }
        }
        chans[i] = buf;
    }
    recorder_.pushRT(chans, nCh, frames);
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

    // Модельный слот → позиция в плотной цепочке (пустые слоты не создают
    // узлов, поэтому chain[slot] ≠ модельный slot при дырах).
    const int pos = chainIndexForSlot(kind, ch, slot);
    if (pos < 0) return false;

    // Проверить, что у целевого узла есть такая позиция цепочки.
    int count = -1;
    switch (kindCode) {
        case 1: if (ch < (int)p->strips.size()) count = p->strips[ch].chainCount; break;
        case 2: if (ch < (int)p->buses.size())  count = p->buses[ch].chainCount;  break;
        case 3: if (ch < (int)p->auxes.size())  count = p->auxes[ch].chainCount;  break;
        case 4: if (ch < (int)p->fx.size())     count = p->fx[ch].chainCount;     break;
        default: break;
    }
    if (count < 0 || pos >= count) return false;

    writeTapSlot(p, kindCode, ch, pos);

    // Смена источника — старые накопления больше не про тот сигнал.
    spectrum_.tap().clear();
    tapCh_.store(ch, std::memory_order_release);
    tapSlot_.store(slot, std::memory_order_release);   // храним МОДЕЛЬНЫЙ слот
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
        // Плеер: если RT бесшовно переключился на следующий трек — обновить
        // метаданные/пики для UI (RT делает это только атомиками).
        player_.syncMetaAfterSwitch();
        // Патчинг каналов трека: при смене трека (в т.ч. бесшовном
        // авто-переходе в плейлисте, где RT меняет curIndex_ без HTTP-ручки)
        // поднять сохранённый патчинг трека в модель микшера.
        restorePlayerPatchIfTrackChanged();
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

// Позиция узла в плотной цепочке (chain) для модельного слота `slot`.
// Пустые/невалидные слоты не создают узлы (fillChain их пропускает), поэтому
// позиция chain = число валидных слотов ДО него. -1 — слот не создаёт узел.
int Session::chainIndexForSlot(const std::string& kind, int ch, int slot) noexcept {
    SlotRef r = slotRef(kind, ch);
    if (!r.slots || slot < 0) return -1;
    int pos = 0;
    const int n = r.count ? r.count->load() : 0;
    for (int j = 0; j < slot; ++j) {
        if (j >= n) break;
        const char* t = (*r.slots)[j].type.c_str();
        if (!t || !t[0]) continue;
        if (isClapSlotType(t) || findNativeKernel(t)) ++pos;
    }
    // Сам слот тоже должен создавать узел — иначе его нет в chain.
    if (slot < n) {
        const char* t = (*r.slots)[slot].type.c_str();
        if (!t || !t[0] || !(isClapSlotType(t) || findNativeKernel(t))) return -1;
    }
    return pos;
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
    const int pos = const_cast<Session*>(this)->chainIndexForSlot(kind, ch, slot);
    if (pos < 0 || pos >= chainCountOf(p, kind, ch)) return {};
    ChainNode* node = const_cast<Session*>(this)->chainOf(kind, ch);
    if (!node) return {};
    clap::Instance* inst = clap::instanceOf(node[pos].state);
    if (!inst) return {};
    return toBase64(inst->saveState());
}

bool Session::setPluginStateBase64(const std::string& kind, int ch, int slot,
                                   const std::string& b64) {
    Plan* p = planForWrite();
    if (!p || ch < 0 || slot < 0) return false;
    const int pos = chainIndexForSlot(kind, ch, slot);
    if (pos < 0 || pos >= chainCountOf(p, kind, ch)) return false;
    ChainNode* node = chainOf(kind, ch);
    if (!node) return false;
    clap::Instance* inst = clap::instanceOf(node[pos].state);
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
    else if (name == "muteGroup") m.muteGroup.store(v < 0 ? -1 : static_cast<int>(v),
                                                    std::memory_order_relaxed);
    else if (name == "postMaster") m.postMaster.store(v != 0.0f ? 1 : 0, std::memory_order_relaxed);
    else if (name == "matrixSrc") m.matrixSrc.store(static_cast<uint8_t>(
                                                    v < 0 ? 0 : (v > 9 ? 9 : static_cast<int>(v))),
                                                    std::memory_order_relaxed);
    else return false;

    std::lock_guard<std::mutex> lk(paramMtx_);
    storeAuxParam(live_.load(std::memory_order_acquire), aux, name, v);
    if (name == "mute" || name == "muteGroup") recountMuteGroups();
    return true;
}

bool Session::trySetFxParam(int fx, const std::string& name, float v) noexcept {
    if (fx < 0 || fx >= model_.fxCount.load(std::memory_order_relaxed)) return false;

    FxModel& m = model_.fx[static_cast<size_t>(fx)];
    if (name == "faderDb")        m.faderDb.value.store(v, std::memory_order_relaxed);
    else if (name == "pan")       m.pan.value.store(v, std::memory_order_relaxed);
    else if (name == "dryDb")     m.dryDb.value.store(v, std::memory_order_relaxed);
    else if (name == "mute")      m.mute.store(v != 0.0f ? 1 : 0, std::memory_order_relaxed);
    else if (name == "muteGroup") m.muteGroup.store(v < 0 ? -1 : static_cast<int>(v),
                                                    std::memory_order_relaxed);
    else if (name == "solo")      m.solo.store(v != 0.0f ? 1 : 0, std::memory_order_relaxed);
    else if (name == "toMaster")  m.toMaster.store(v != 0.0f ? 1 : 0, std::memory_order_relaxed);
    else return false;

    std::lock_guard<std::mutex> lk(paramMtx_);
    storeFxParam(live_.load(std::memory_order_acquire), fx, name, v);
    if (name == "mute" || name == "muteGroup") recountMuteGroups();
    return true;
}

bool Session::trySetMasterParam(const std::string& name, float v) noexcept {
    // MUTEGROUP: параметр muteGroupN (0..7) — явный флаг группы (1 = заглушить).
    if (name.rfind("muteGroup", 0) == 0 && name.size() > 9) {
        const char* tail = name.c_str() + 9;
        if (*tail < '0' || *tail > '7' || tail[1] != '\0') return false;  // ровно одна цифра 0..7
        const int g = *tail - '0';
        if (g < 0 || g >= 8) return false;
        {
            std::lock_guard<std::mutex> lk(paramMtx_);
            uint32_t m = model_.muteGroupToggle.load(std::memory_order_relaxed);
            if (v != 0.0f) m |= (1u << g); else m &= ~(1u << g);
            model_.muteGroupToggle.store(m, std::memory_order_relaxed);
            recountMuteGroups();
        }
        return true;
    }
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
    const int na = model_.auxCount.load(std::memory_order_relaxed);
    for (int i = 0; i < na; ++i) {
        const auto& a = model_.auxes[static_cast<size_t>(i)];
        const int g = a.muteGroup.load(std::memory_order_relaxed);
        if (g >= 0 && g < 32 && a.mute.load(std::memory_order_relaxed))
            mask |= (1u << g);
    }
    const int nf = model_.fxCount.load(std::memory_order_relaxed);
    for (int i = 0; i < nf; ++i) {
        const auto& f = model_.fx[static_cast<size_t>(i)];
        const int g = f.muteGroup.load(std::memory_order_relaxed);
        if (g >= 0 && g < 32 && f.mute.load(std::memory_order_relaxed))
            mask |= (1u << g);
    }
    model_.muteGroupMask.store(mask, std::memory_order_relaxed);
    // Явный toggle (кнопка MUTEGROUP) тоже глушит группу — итоговая маска.
    const uint32_t finalMask = mask | model_.muteGroupToggle.load(std::memory_order_relaxed);
    model_.muteGroupMaskFinal.store(finalMask, std::memory_order_relaxed);
    // Вызывается под paramMtx_ (из trySet*Param) — не берём его заново.
    if (Plan* p = live_.load(std::memory_order_acquire))
        p->master.muteGroupMask.store(finalMask, std::memory_order_relaxed);
}

void Session::clearClips() noexcept {
    std::lock_guard<std::mutex> lk(paramMtx_);
    Plan* p = live_.load(std::memory_order_acquire);
    if (!p) return;
    for (int i = 0; i < p->strips.size(); ++i) p->strips[i].clip.store(0, std::memory_order_relaxed);
    for (int i = 0; i < p->buses.size(); ++i)  p->buses[i].clip.store(0, std::memory_order_relaxed);
    for (int i = 0; i < p->auxes.size(); ++i)  p->auxes[i].clip.store(0, std::memory_order_relaxed);
    for (int i = 0; i < p->fx.size(); ++i)     p->fx[i].clip.store(0, std::memory_order_relaxed);
    // Мастер. Раньше не сбрасывался — лампа залипала.
    p->master.masterClip.store(0, std::memory_order_relaxed);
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
    s.latencySamples = p ? p->latencySamples : 0;
    s.deferredPlans = deferred_.pending();
    return s;
}

} // namespace mixg
