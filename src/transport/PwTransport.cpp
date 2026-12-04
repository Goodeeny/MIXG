// MIX.G — транспорт на PipeWire (pw_filter).
//
// Один узел в графе PipeWire: N входов и N выходов. DSP-граф крутится в
// RT-потоке PipeWire. Устройства, hotplug, xrun-recovery, передискретизация
// и подключение к XR18 — всё делает PipeWire. Мы только:
//   * создаём узел с аудиопортами in_1..in_N и out_1..out_N (float32 planar);
//   * в process() читаем входные area и зовём callback_;
//   * раскладываем выход callback_ по выходным area.
//
// Почему PW_FILTER, а не свой поток:
//   PipeWire зовёт process() из своего RT-потока с уже настроенными
//   приоритетами/affinity. Нам не нужно своё ожидание DMA/IRQ.
//
// Почему planar float32:
//   Родной формат SPA и LSP-ядра. Если XR18 отдаёт S32 — PipeWire
//   конвертирует сам на границе узла.
#include "transport/PwTransport.h"

#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <spa/param/param.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <vector>

namespace mixg {

namespace {

using clk = std::chrono::steady_clock;

inline uint64_t usSince(clk::time_point t0) {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                     clk::now() - t0).count());
}

// Регистрация формата: все каналы planar float32.
const struct spa_pod* buildFormat(struct spa_pod_builder* b, uint32_t rate, int ch) {
    struct spa_audio_info_raw info = {};
    info.format = SPA_AUDIO_FORMAT_F32P;
    info.rate   = rate;
    info.channels = static_cast<uint32_t>(ch);
    return spa_format_audio_raw_build(b, SPA_PARAM_EnumFormat, &info);
}

} // namespace

struct PwTransport::Impl {
    pw_thread_loop* loop   = nullptr;
    pw_filter*      filter = nullptr;

    // Порты держим, чтобы видеть, какие реально подключены (для будущей
    // диагностики в UI). На RT-путь не влияет.
    std::vector<pw_filter_port*> inPorts;
    std::vector<pw_filter_port*> outPorts;

    // Буферы на максимум кадров. PipeWire может позвать с меньшим n_frames —
    // используем первые n.
    std::vector<std::vector<float>> inChans;   // inCh → [capacity]
    std::vector<std::vector<float>> outChans;  // outCh → [capacity]
    std::vector<const float*> inPtr;
    std::vector<float*>       outPtr;

    size_t capacity = 0;    // на сколько кадров аллоцировано
    int    inCh     = 0;
    int    outCh    = 0;

    // Диагностика: сколько process() вызвал PipeWire.
    std::atomic<uint64_t> processCount{0};
};

namespace {

// ---- коллбеки фильтра ------------------------------------------------

void onFilterProcess(void* userdata, struct pw_filter* filter,
                     struct spa_io_position* position) {
    auto* self = static_cast<PwTransport*>(userdata);
    self->rtProcess(filter, position);
}

void onFilterStateChanged(void* userdata, struct pw_filter* /*filter*/,
                          enum pw_filter_state old, enum pw_filter_state state,
                          const char* error) {
    auto* self = static_cast<PwTransport*>(userdata);
    self->onState(static_cast<int>(old), static_cast<int>(state), error);
}

void onFilterDestroy(void* userdata) {
    auto* self = static_cast<PwTransport*>(userdata);
    self->onDestroyed();
}

// Соединение портов: PipeWire сообщает о каждом link — полезно только
// для лога/будущих метрик, DSP идёт независимо.
// (не используется пока)

// ---- pw_filter_events ------------------------------------------------
constexpr struct pw_filter_events kFilterEvents = {
    .version = PW_VERSION_FILTER_EVENTS,
    .destroy = onFilterDestroy,
    .state_changed = onFilterStateChanged,
    .io_changed = nullptr,
    .param_changed = nullptr,
    .add_buffer = nullptr,
    .remove_buffer = nullptr,
    .process = onFilterProcess,
    .drained = nullptr,
};

} // namespace

// ---------------------------------------------------------------------------
// Публичные методы.
// ---------------------------------------------------------------------------

PwTransport::PwTransport(const Config& cfg) : cfg_(cfg) {}
PwTransport::~PwTransport() { close(); }

bool PwTransport::open(std::string& err) {
    if (impl_ || running_.load()) { err = "already open"; return false; }

    pw_init(nullptr, nullptr);

    impl_ = new Impl();
    impl_->inCh  = std::max(1, cfg_.inCh);
    impl_->outCh = std::max(1, cfg_.outCh);
    // 256 кадров с запасом: PipeWire при quantum=64 может объединять
    // блоки, и 256 даст запас без перевыделения в RT-потоке.
    impl_->capacity = 256;
    impl_->inChans.resize(impl_->inCh);
    impl_->outChans.resize(impl_->outCh);
    for (auto& v : impl_->inChans)  v.assign(impl_->capacity, 0.0f);
    for (auto& v : impl_->outChans) v.assign(impl_->capacity, 0.0f);
    impl_->inPtr.resize(impl_->inCh);
    impl_->outPtr.resize(impl_->outCh);

    impl_->loop = pw_thread_loop_new("mixg-pw", nullptr);
    if (!impl_->loop) {
        err = "pw_thread_loop_new failed";
        close();
        return false;
    }

    const pw_properties* props = pw_properties_new(
        PW_KEY_NODE_NAME,        cfg_.nodeName.c_str(),
        PW_KEY_MEDIA_TYPE,       "Audio",
        PW_KEY_MEDIA_CATEGORY,   "Mixer",
        PW_KEY_MEDIA_ROLE,       "Production",
        PW_KEY_NODE_DESCRIPTION, "MIX.G live mixer",
        // Lock quantum: PipeWire не будет менять nFrames на ходу (иначе
        // DSP-счётчики и задержки глядят на разные кванты).
        PW_KEY_NODE_LOCK_QUANTUM, "true",
        nullptr);
    if (cfg_.rtPrio > 0) {
        char buf[8];
        std::snprintf(buf, sizeof(buf), "%d", cfg_.rtPrio);
        pw_properties_set(props, PW_KEY_NODE_RT_PRIO, buf);
    }
    impl_->filter = pw_filter_new_simple(pw_thread_loop_get_loop(impl_->loop),
                                         cfg_.nodeName.c_str(), props,
                                         &kFilterEvents, this);
    if (!impl_->filter) {
        err = "pw_filter_new_simple failed";
        close();
        return false;
    }

    // Входы.
    for (int c = 0; c < impl_->inCh; ++c) {
        char name[32];
        std::snprintf(name, sizeof(name), "in_%d", c + 1);
        pw_filter_port* p = pw_filter_add_port(
            impl_->filter, PW_DIRECTION_INPUT, PW_FILTER_PORT_FLAG_MAP_BUFFERS,
            0, pw_properties_new(PW_KEY_FORMAT_DSP, "32 bit float planar",
                                 PW_KEY_PORT_NAME, name, nullptr),
            nullptr, 0);
        impl_->inPorts.push_back(p);
    }
    // Выходы.
    for (int c = 0; c < impl_->outCh; ++c) {
        char name[32];
        std::snprintf(name, sizeof(name), "out_%d", c + 1);
        pw_filter_port* p = pw_filter_add_port(
            impl_->filter, PW_DIRECTION_OUTPUT, PW_FILTER_PORT_FLAG_MAP_BUFFERS,
            0, pw_properties_new(PW_KEY_FORMAT_DSP, "32 bit float planar",
                                 PW_KEY_PORT_NAME, name, nullptr),
            nullptr, 0);
        impl_->outPorts.push_back(p);
    }

    {
        // С block-локом — иначе PipeWire гонка с RT-потоком на графе.
        pw_thread_loop_lock(impl_->loop);
        uint8_t buf[1024];
        spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof(buf));
        const struct spa_pod* params[1] = { buildFormat(&b, cfg_.rate, impl_->inCh) };
        pw_filter_update_params(impl_->filter, nullptr, params, 1);
        pw_thread_loop_unlock(impl_->loop);
    }

    if (pw_thread_loop_start(impl_->loop) < 0) {
        err = "pw_thread_loop_start failed";
        close();
        return false;
    }
    running_.store(true, std::memory_order_relaxed);
    return true;
}

void PwTransport::close() {
    if (!impl_) return;
    running_.store(false, std::memory_order_relaxed);
    if (impl_->loop) pw_thread_loop_stop(impl_->loop);
    if (impl_->filter) pw_filter_destroy(impl_->filter);
    if (impl_->loop) pw_thread_loop_destroy(impl_->loop);
    delete impl_;
    impl_ = nullptr;
    running_.store(false, std::memory_order_relaxed);
}

void PwTransport::start() {
    if (!impl_ || !impl_->loop) return;
    pw_thread_loop_lock(impl_->loop);
    pw_filter_set_active(impl_->filter, true);
    pw_thread_loop_unlock(impl_->loop);
    running_.store(true, std::memory_order_relaxed);
}

void PwTransport::stop() {
    if (!impl_ || !impl_->loop) return;
    pw_thread_loop_lock(impl_->loop);
    pw_filter_set_active(impl_->filter, false);
    pw_thread_loop_unlock(impl_->loop);
    running_.store(false, std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------
// RT-процесс: вызывается из RT-потока PipeWire.
// ---------------------------------------------------------------------------
void PwTransport::rtProcess(pw_filter* filter, spa_io_position* position) {
    (void)filter;
    if (!impl_) return;

    const uint32_t nFrames = position->clock.duration;
    const uint32_t rate    = position->clock.rate.denom ? position->clock.rate.denom
                                                       : cfg_.rate;
    if (nFrames == 0 || nFrames > impl_->capacity || impl_->inChans.empty()) return;

    const auto tWake = clk::now();

    // Собираем входы. Не все порты могут быть подключены: тогда area = nullptr,
    // и обработчик обязан получить тишину — это контракт AudioTransport.
    for (int c = 0; c < impl_->inCh; ++c) {
        auto* buf = static_cast<struct spa_buffer*>(
            pw_filter_get_dsp_buffer(impl_->inPorts[static_cast<size_t>(c)], nFrames));
        if (buf && buf->n_datas > 0 && buf->datas[0].data) {
            std::memcpy(impl_->inChans[static_cast<size_t>(c)].data(),
                        buf->datas[0].data,
                        nFrames * sizeof(float));
            impl_->inPtr[static_cast<size_t>(c)] = impl_->inChans[static_cast<size_t>(c)].data();
        } else {
            impl_->inPtr[static_cast<size_t>(c)] = nullptr;
        }
    }

    // Выходы: сброс + указатели на наши буферы.
    for (int c = 0; c < impl_->outCh; ++c) {
        std::memset(impl_->outChans[static_cast<size_t>(c)].data(), 0,
                    nFrames * sizeof(float));
        impl_->outPtr[static_cast<size_t>(c)] = impl_->outChans[static_cast<size_t>(c)].data();
    }

    const auto t0 = clk::now();
    if (callback_) {
        callback_(impl_->inPtr.data(), impl_->inCh,
                  impl_->outPtr.data(), impl_->outCh,
                  static_cast<int>(nFrames));
    }
    const auto t1 = clk::now();

    // Раскладываем выход в area.
    for (int c = 0; c < impl_->outCh; ++c) {
        auto* buf = static_cast<struct spa_buffer*>(
            pw_filter_get_dsp_buffer(impl_->outPorts[static_cast<size_t>(c)], nFrames));
        if (buf && buf->n_datas > 0 && buf->datas[0].data) {
            std::memcpy(buf->datas[0].data,
                        impl_->outChans[static_cast<size_t>(c)].data(),
                        nFrames * sizeof(float));
        }
    }

    // Статистика: proc — только DSP, wake — весь процесс от входа до выхода.
    const uint64_t usProc = usSince(t0);
    const uint64_t usWake = usSince(tWake);
    stats_.blocks++;
    if (usProc > stats_.maxProcUs) stats_.maxProcUs = usProc;
    if (usWake > stats_.maxWakeUs) stats_.maxWakeUs = usWake;
    stats_.avgProcUs = stats_.avgProcUs * 0.995 + static_cast<double>(usProc) * 0.005;
    stats_.avgWakeUs = stats_.avgWakeUs * 0.995 + static_cast<double>(usWake) * 0.005;
    const double budget = 1.0e6 * static_cast<double>(nFrames) / static_cast<double>(rate);
    stats_.dspLoadPct = 100.0 * stats_.avgProcUs / (budget > 0 ? budget : 1.0);

    impl_->processCount.fetch_add(1, std::memory_order_relaxed);
}

void PwTransport::onState(int old, int state, const char* error) {
    (void)old;
    if (error) std::fprintf(stderr, "mixg(pw): state %d: %s\n", state, error);
    if (state == PW_FILTER_STATE_ERROR) {
        lost_.store(true, std::memory_order_relaxed);
        Stats s = stats_;
        s.deviceLost = true;
        s.reconnects += 1;
        stats_ = s;
    } else if (state == PW_FILTER_STATE_PAUSED || state == PW_FILTER_STATE_STREAMING) {
        lost_.store(false, std::memory_order_relaxed);
        Stats s = stats_;
        s.deviceLost = false;
        stats_ = s;
    }
}

void PwTransport::onDestroyed() {
    lost_.store(true, std::memory_order_relaxed);
}

} // namespace mixg
