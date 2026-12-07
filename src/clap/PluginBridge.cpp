#include "clap/PluginBridge.h"

#include <algorithm>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <utility>

#include <dlfcn.h>

namespace mixg::clap {

namespace {

constexpr uint32_t kMaxEventFrames = 256;

// Реестр разделяемых библиотек по пути. Сканер/хостинг — control-поток,
// но доступ к реестру сериализуем мьютексом на случай параллельной загрузки.
std::mutex g_libMutex;
std::unordered_map<std::string, std::weak_ptr<SharedLibrary>> g_libs;

} // namespace

SharedLibrary::~SharedLibrary() {
    if (entry) entry->deinit();
    if (handle) dlclose(handle);
}

std::shared_ptr<SharedLibrary> acquireLibrary(const std::string& path,
                                             std::string* error) {
    std::lock_guard<std::mutex> lk(g_libMutex);
    auto it = g_libs.find(path);
    if (it != g_libs.end()) {
        if (auto sp = it->second.lock()) {
            sp->refs++;
            return sp;
        }
    }
    void* h = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        if (error) *error = "cannot load " + path;
        return nullptr;
    }
    auto rawEntry = static_cast<const clap_plugin_entry_t*>(dlsym(h, "clap_entry"));
    if (!rawEntry || !clap_version_is_compatible(rawEntry->clap_version)) {
        dlclose(h);
        if (error) *error = "not a CLAP library";
        return nullptr;
    }
    // init — ровно один раз на библиотеку.
    if (!rawEntry->init(path.c_str())) {
        dlclose(h);
        if (error) *error = "clap init failed";
        return nullptr;
    }
    auto lib = std::make_shared<SharedLibrary>();
    lib->handle = h;
    lib->entry = rawEntry;
    lib->refs = 1;
    g_libs[path] = lib;
    return lib;
}

// --- Хост-объект: один на экземпляр плагина. ---
struct HostContext {
    clap_host_t host{};
    Instance*   owner = nullptr;

    // Буфер входных событий на блок (фиксированный, RT-safe).
    clap_event_param_value_t eventBuf[kMaxEventFrames];
    clap_input_events_t      inEvents{};
    clap_output_events_t     outEvents{};
    uint32_t                 eventCount = 0;

    clap_audio_buffer_t audioIn{};
    clap_audio_buffer_t audioOut{};
    clap_process_t      process{};
};

namespace {

// --- clap_host_t ---
const void* hostGetExtension(const clap_host_t* host, const char* id) {
    if (!id) return nullptr;

    if (std::strcmp(id, CLAP_EXT_PARAMS) == 0) {
        static const clap_host_params_t params{
            [](const clap_host_t* h, clap_param_rescan_flags) {
                auto* c = static_cast<HostContext*>(h->host_data);
                if (c && c->owner) c->owner->onParamsRescan();
            },
            [](const clap_host_t*, clap_id, clap_param_clear_flags) {},
            [](const clap_host_t*) {},
        };
        return &params;
    }
    if (std::strcmp(id, CLAP_EXT_LATENCY) == 0) {
        static const clap_host_latency_t latency{
            [](const clap_host_t* h) {
                auto* c = static_cast<HostContext*>(h->host_data);
                if (c && c->owner) c->owner->onLatencyChanged();
            },
        };
        return &latency;
    }
    if (std::strcmp(id, CLAP_EXT_LOG) == 0) {
        static const clap_host_log_t log{
            [](const clap_host_t*, clap_log_severity, const char*) {},
        };
        return &log;
    }
    return nullptr;
}

void hostRequestRestart(const clap_host_t*) {}
void hostRequestProcess(const clap_host_t*) {}
void hostRequestCallback(const clap_host_t*) {}

// --- списки событий ---
uint32_t inEventsSize(const clap_input_events_t* list) {
    return static_cast<HostContext*>(list->ctx)->eventCount;
}

const clap_event_header_t* inEventsGet(const clap_input_events_t* list, uint32_t index) {
    auto* ctx = static_cast<HostContext*>(list->ctx);
    if (index >= ctx->eventCount) return nullptr;
    return &ctx->eventBuf[index].header;
}

bool outEventsTryPush(const clap_output_events_t*, const clap_event_header_t*) {
    return true;
}

// --- сериализация состояния ---
int64_t writeCb(const clap_ostream_t* stream, const void* buffer, uint64_t size) {
    auto* v = static_cast<std::vector<uint8_t>*>(stream->ctx);
    const auto* p = static_cast<const uint8_t*>(buffer);
    v->insert(v->end(), p, p + size);
    return static_cast<int64_t>(size);
}

struct ReadCtx {
    const std::vector<uint8_t>* data;
    size_t pos;
};

int64_t readCb(const clap_istream_t* stream, void* buffer, uint64_t size) {
    auto* ctx = static_cast<ReadCtx*>(stream->ctx);
    const uint64_t avail = ctx->data->size() - ctx->pos;
    const uint64_t n = std::min(size, avail);
    std::memcpy(buffer, ctx->data->data() + ctx->pos, static_cast<size_t>(n));
    ctx->pos += static_cast<size_t>(n);
    return static_cast<int64_t>(n);
}

} // namespace

// ================= Instance =================

Instance::~Instance() { destroy(); }

bool Instance::load(const std::string& path, const std::string& pluginId,
                    std::string* error) {
    lib_ = acquireLibrary(path, error);
    if (!lib_) {
        return false;
    }
    entry_ = lib_->entry;

    auto factory = static_cast<const clap_plugin_factory_t*>(
        entry_->get_factory(CLAP_PLUGIN_FACTORY_ID));
    if (!factory) {
        if (error) *error = "no plugin factory";
        destroy();
        return false;
    }

    hostCtx_ = new HostContext();
    hostCtx_->owner = this;
    hostCtx_->host.clap_version     = CLAP_VERSION;
    hostCtx_->host.host_data        = hostCtx_;
    hostCtx_->host.name             = "MIX.G";
    hostCtx_->host.vendor           = "MIX.G";
    hostCtx_->host.url              = "";
    hostCtx_->host.version          = "1.0";
    hostCtx_->host.get_extension    = &hostGetExtension;
    hostCtx_->host.request_restart  = &hostRequestRestart;
    hostCtx_->host.request_process  = &hostRequestProcess;
    hostCtx_->host.request_callback = &hostRequestCallback;

    hostCtx_->inEvents.ctx       = hostCtx_;
    hostCtx_->inEvents.size      = &inEventsSize;
    hostCtx_->inEvents.get       = &inEventsGet;
    hostCtx_->outEvents.ctx      = hostCtx_;
    hostCtx_->outEvents.try_push = &outEventsTryPush;

    plugin_ = factory->create_plugin(factory, &hostCtx_->host, pluginId.c_str());
    if (!plugin_) {
        if (error) *error = "create_plugin failed";
        destroy();
        return false;
    }
    if (!plugin_->init(plugin_)) {
        if (error) *error = "plugin init failed";
        destroy();
        return false;
    }

    paramsExt_  = static_cast<const clap_plugin_params_t*>(
        plugin_->get_extension(plugin_, CLAP_EXT_PARAMS));
    latencyExt_ = static_cast<const clap_plugin_latency_t*>(
        plugin_->get_extension(plugin_, CLAP_EXT_LATENCY));
    stateExt_   = static_cast<const clap_plugin_state_t*>(
        plugin_->get_extension(plugin_, CLAP_EXT_STATE));
    // portsExt_ — для будущей проверки стерео-портов; сейчас не требуется.
    portsExt_   = static_cast<const clap_plugin_audio_ports_t*>(
        plugin_->get_extension(plugin_, CLAP_EXT_AUDIO_PORTS));
    (void)portsExt_;

    // Реальные каналы плагина: стерео-вставка должна знать, будет ли моно
    // плагин обрабатывать оба канала или только один.
    if (portsExt_) {
        const uint32_t portCount = portsExt_->count(plugin_, false);
        if (portCount > 0) {
            clap_audio_port_info_t port{};
            if (portsExt_->get(plugin_, 0, false, &port))
                inChannels_ = static_cast<int>(port.channel_count);
        }
        const uint32_t outCount = portsExt_->count(plugin_, true);
        if (outCount > 0) {
            clap_audio_port_info_t port{};
            if (portsExt_->get(plugin_, 0, true, &port))
                outChannels_ = static_cast<int>(port.channel_count);
        }
    }

    rebuildParamCache();
    return true;
}

void Instance::rebuildParamCache() {
    params_.clear();
    if (!paramsExt_) return;

    const uint32_t n = paramsExt_->count(plugin_);
    params_.reserve(n);
    for (uint32_t i = 0; i < n; ++i) {
        clap_param_info_t info{};
        if (!paramsExt_->get_info(plugin_, i, &info)) continue;
        ParamInfo p;
        p.id    = info.id;
        p.name  = info.name;
        p.min   = info.min_value;
        p.max   = info.max_value;
        p.def   = info.default_value;
        p.flags = info.flags;
        params_.push_back(std::move(p));
    }
}

bool Instance::configure(int sampleRate, int period, std::string* error) {
    if (!plugin_) {
        if (error) *error = "plugin not loaded";
        return false;
    }
    sampleRate_ = sampleRate;
    maxFrames_  = period;

    // Стерео-вставка требует стерео-входа. Моно-плагин обрабатывается
    // как есть — плагин сам решает, что делать с каналами.
    if (inChannels_ != 2 && inChannels_ != 1) {
        if (error) *error = "unsupported channel count " + std::to_string(inChannels_);
        return false;
    }

    outL_.assign(static_cast<size_t>(period), 0.0f);
    outR_.assign(static_cast<size_t>(period), 0.0f);

    if (!plugin_->activate(plugin_, static_cast<double>(sampleRate), 1,
                           static_cast<uint32_t>(period))) {
        if (error) *error = "activate failed";
        return false;
    }
    if (!plugin_->start_processing(plugin_)) {
        plugin_->deactivate(plugin_);
        if (error) *error = "start_processing failed";
        return false;
    }
    active_ = true;
    onLatencyChanged();
    return true;
}

void Instance::destroy() noexcept {
    if (plugin_) {
        if (active_) {
            plugin_->stop_processing(plugin_);
            plugin_->deactivate(plugin_);
            active_ = false;
        }
        plugin_->destroy(plugin_);
        plugin_ = nullptr;
    }
    paramsExt_ = nullptr;
    latencyExt_ = nullptr;
    stateExt_ = nullptr;
    portsExt_ = nullptr;

    delete hostCtx_;
    hostCtx_ = nullptr;

    entry_ = nullptr;
    lib_.reset();   // deinit+dlclose — когда последний экземпляр уйдёт
}

void Instance::onParamsRescan() { rebuildParamCache(); }

void Instance::onLatencyChanged() {
    latency_ = (latencyExt_ && plugin_) ? latencyExt_->get(plugin_) : 0;
}

bool Instance::setParam(clap_id id, double value) noexcept {
    return eventQueue_.push(ParamEvent{ id, value });
}

double Instance::getParam(clap_id id) const noexcept {
    double v = 0.0;
    if (paramsExt_ && plugin_) paramsExt_->get_value(plugin_, id, &v);
    return v;
}

void Instance::process(float* L, float* R, uint32_t frames) noexcept {
    if (!plugin_ || !active_ || !hostCtx_) return;
    const uint32_t n = std::min<uint32_t>(frames, static_cast<uint32_t>(maxFrames_));
    if (n == 0) return;

    // Отложенные события параметров → буфер хоста.
    hostCtx_->eventCount = 0;
    ParamEvent ev{};
    while (hostCtx_->eventCount < kMaxEventFrames && eventQueue_.pop(ev)) {
        auto& e = hostCtx_->eventBuf[hostCtx_->eventCount++];
        std::memset(&e, 0, sizeof(e));
        e.header.size     = sizeof(e);
        e.header.time     = 0;
        e.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
        e.header.type     = CLAP_EVENT_PARAM_VALUE;
        e.param_id        = ev.id;
        e.note_id         = -1;
        e.port_index      = -1;
        e.channel         = -1;
        e.key             = -1;
        e.value           = ev.value;
    }

    // In-place: вход и выход — одни и те же буферы.
    //
    // Число каналов учитываем по реальному порту плагина: моно-плагин
    // получит 1 вход/выход, стерео — 2. Мы всегда прогоняем L и R отдельно
    // (моно-плагин дважды — по разу на канал) — так не теряется панорама.
    float* inPtrs[2]  = { L, R };
    float* outPtrs[2] = { L, R };

    hostCtx_->audioIn.data32        = inPtrs;
    hostCtx_->audioIn.channel_count = static_cast<uint32_t>(inChannels_);
    hostCtx_->audioIn.data64        = nullptr;
    hostCtx_->audioIn.latency       = 0;
    hostCtx_->audioIn.constant_mask = 0;
    hostCtx_->audioOut              = hostCtx_->audioIn;
    hostCtx_->audioOut.data32       = outPtrs;
    hostCtx_->audioOut.channel_count = static_cast<uint32_t>(outChannels_);

    // params.flush: некоторые плагины применяют значения из событий только
    // после явного flush — без этого get_value остаётся старым.
    if (paramsExt_ && paramsExt_->flush) {
        paramsExt_->flush(plugin_, &hostCtx_->inEvents, &hostCtx_->outEvents);
    }

    clap_process_t& pc = hostCtx_->process;
    std::memset(&pc, 0, sizeof(pc));
    pc.frames_count        = n;
    pc.steady_time         = -1;
    pc.transport           = nullptr;
    pc.audio_inputs        = &hostCtx_->audioIn;
    pc.audio_inputs_count  = 1;
    pc.audio_outputs       = &hostCtx_->audioOut;
    pc.audio_outputs_count = 1;
    pc.in_events           = &hostCtx_->inEvents;
    pc.out_events          = &hostCtx_->outEvents;

    plugin_->process(plugin_, &pc);
}

std::vector<uint8_t> Instance::saveState() const {
    std::vector<uint8_t> out;
    if (!stateExt_ || !plugin_) return out;
    clap_ostream_t stream{};
    stream.ctx   = &out;
    stream.write = &writeCb;
    stateExt_->save(plugin_, &stream);
    return out;
}

bool Instance::loadState(const std::vector<uint8_t>& data) {
    if (!stateExt_ || !plugin_) return false;
    ReadCtx ctx{ &data, 0 };
    clap_istream_t stream{};
    stream.ctx  = &ctx;
    stream.read = &readCb;
    return stateExt_->load(plugin_, &stream);
}

// --- DPF state: адресные ключи (например, пути IR/NAM у AmpForge) ---
// Формат потока DPF-CLAP: "__dpf_state_begin__\0 key\0 value\0 ...
// __dpf_state_end__\0 __dpf_parameters_begin__ ... \xfe".
// getStateKey — сохранить состояние и вытащить значение ключа;
// setStateKey — пройти весь поток, заменив значение ключа (или добавив пару
// перед __dpf_state_end__), затем загрузить обратно.
namespace {
constexpr const char* kStateBegin = "__dpf_state_begin__";
constexpr const char* kStateEnd   = "__dpf_state_end__";
}

std::string Instance::getStateKey(const std::string& key) const {
    const std::vector<uint8_t> raw = saveState();
    if (raw.empty()) return {};
    const char* buf = reinterpret_cast<const char*>(raw.data());
    const size_t len = raw.size();
    size_t i = 0;
    // Найти begin.
    size_t begin = std::string::npos;
    for (; i + std::strlen(kStateBegin) <= len; ++i) {
        if (std::strncmp(buf + i, kStateBegin, std::strlen(kStateBegin)) == 0) {
            begin = i + std::strlen(kStateBegin) + 1; break;
        }
    }
    if (begin == std::string::npos) return {};
    // Пары key\0value\0 до __dpf_state_end__.
    i = begin;
    while (i < len) {
        if (std::strncmp(buf + i, kStateEnd, std::strlen(kStateEnd)) == 0) break;
        const char* k = buf + i; const size_t klen = std::strlen(k);
        i += klen + 1;
        if (i >= len) break;
        const char* v = buf + i; const size_t vlen = std::strlen(v);
        i += vlen + 1;
        if (key == k) return std::string(v, vlen);
    }
    return {};
}

bool Instance::setStateKey(const std::string& key, const std::string& value) {
    const std::vector<uint8_t> raw = saveState();
    if (raw.empty()) return false;
    const std::string in(reinterpret_cast<const char*>(raw.data()), raw.size());

    std::string out;
    size_t i = 0;
    bool replaced = false;
    const size_t len = in.size();
    while (i < len) {
        const char* p = in.data() + i;
        const size_t seg = std::strlen(p);
        // Копируем сегмент + \0.
        if (!replaced && key == p && seg == key.size()) {
            // Следующий сегмент — значение: заменим.
            out.append(key); out.push_back('\0');
            out.append(value); out.push_back('\0');
            i += seg + 1;
            // пропустить старое значение
            if (i < len) { const size_t vseg = std::strlen(in.data() + i); i += vseg + 1; }
            replaced = true;
            continue;
        }
        if (!replaced && std::strncmp(p, kStateEnd, std::strlen(kStateEnd)) == 0) {
            // Вставляем новую пару перед __dpf_state_end__.
            out.append(key); out.push_back('\0');
            out.append(value); out.push_back('\0');
            replaced = true;
        }
        out.append(p, seg); out.push_back('\0');
        i += seg + 1;
    }
    if (!replaced) return false;
    std::vector<uint8_t> data(out.begin(), out.end());
    if (data.empty() || data.back() != 0xFE) data.push_back(0xFE);
    return loadState(data);
}

} // namespace mixg::clap
