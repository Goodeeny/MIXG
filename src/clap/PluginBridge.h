// MIX.G — адаптер CLAP-плагина под контракт ядра (KernelDesc).
//
// Архитектурное решение: плагин НЕ порождает отдельный «тип ядра».
// Одно статическое описание `clapKernelDesc()` обслуживает любой CLAP-
// плагин: дескриптор берёт экземпляр пользователя через state каждого слота.
// Параметры — динамический список ID; снимок в float[] делает control-поток.
//
// Жизненный цикл (control-поток):
//   load() → configure(sampleRate, period) → set()/process() … → destroy()
#pragma once

#include "core/SpscQueue.h"
#include "dsp/Kernel.h"

#include <clap/clap.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace mixg::clap {

// Разделяемая загрузка .clap: clap_entry->init() должен вызываться
// РОВНО ОДИН РАЗ на библиотеку (LSP делит один .so на 184 плагина;
// повторный init ломает фабрику ¾ «no plugin factory»).
// Реестр по пути: первый load делает dlopen+init, последний destroy —
// deinit+dlclose. Экземпляры держат shared_ptr<SharedLibrary>.
struct SharedLibrary {
    void*  handle   = nullptr;
    const clap_plugin_entry_t* entry = nullptr;
    int    refs     = 0;
    ~SharedLibrary();
};

// Получить (или загрузить) библиотеку по пути. nullptr при ошибке.
std::shared_ptr<SharedLibrary> acquireLibrary(const std::string& path,
                                             std::string* error);

struct ParamInfo {
    clap_id id   = 0;
    std::string name;
    double  min  = 0.0;
    double  max  = 1.0;
    double  def  = 0.0;
    uint32_t flags = 0;
};

// Хост-объект плагина; полностью определён в .cpp.
struct HostContext;

// Один загруженный экземпляр плагина.
class Instance {
public:
    Instance() = default;
    ~Instance();

    Instance(const Instance&)            = delete;
    Instance& operator=(const Instance&) = delete;

    // Загрузить .clap и создать плагин с данным ID. false — ошибка.
    bool load(const std::string& path, const std::string& pluginId, std::string* error);

    // Активировать для конкретных параметров потока.
    bool configure(int sampleRate, int period, std::string* error = nullptr);

    void destroy() noexcept;

    // --- RT: обработка блока (L/R in-place). ---
    void process(float* L, float* R, uint32_t frames) noexcept;

    // --- Параметры (control-поток). ---
    const std::vector<ParamInfo>& params() const noexcept { return params_; }
    bool   setParam(clap_id id, double value) noexcept;   // через очередь в RT
    double getParam(clap_id id) const noexcept;

    // Состояние плагина (сохранение сессии).
    std::vector<uint8_t> saveState() const;
    bool loadState(const std::vector<uint8_t>& data);

    // DPF-состояние (CLAP-плагины на DPF): адресное чтение/запись ключа
    // в потоке state (напр. cabinet_ir_path / nam_model_path у AmpForge).
    // Возвращает значение ключа (пусто, если нет).
    std::string getStateKey(const std::string& key) const;
    // Установить ключ (перезапись существующего значения или добавление).
    bool setStateKey(const std::string& key, const std::string& value);

    uint32_t latencySamples() const noexcept { return latency_; }
    bool     active() const noexcept { return active_; }

    // Реальная конфигурация аудио-портов (из clap.audio-ports).
    int inputChannels()  const noexcept { return inChannels_; }
    int outputChannels() const noexcept { return outChannels_; }

    // Хуки от хост-расширений.
    void onParamsRescan();
    void onLatencyChanged();

private:
    void rebuildParamCache();

    HostContext* hostCtx_ = nullptr;
    std::shared_ptr<SharedLibrary> lib_;   // общая библиотека (refcounted)

    const clap_plugin_entry_t*       entry_      = nullptr;
    const clap_plugin_t*             plugin_     = nullptr;
    const clap_plugin_params_t*      paramsExt_  = nullptr;
    const clap_plugin_latency_t*     latencyExt_ = nullptr;
    const clap_plugin_state_t*       stateExt_   = nullptr;
    const clap_plugin_audio_ports_t* portsExt_   = nullptr;

    std::vector<ParamInfo> params_;
    int      sampleRate_ = 48000;
    int      maxFrames_  = 64;
    bool     active_     = false;
    uint32_t latency_    = 0;
    int      inChannels_  = 2;   // из clap.audio-ports
    int      outChannels_ = 2;

    // Буферы выхода плагина (вход — in-place, те же указатели).
    std::vector<float> outL_, outR_;

    // События параметров control → RT.
    struct ParamEvent { clap_id id; double value; };
    SpscQueue<ParamEvent, 256> eventQueue_;
};

// Описание ядра для CLAP. Одно на все CLAP-плагины.
// state слота — внутренний State в ClapKernel.cpp.
const KernelDesc& clapKernelDesc();

// Создать состояние ядра-обёртки для конкретного плагина (control-поток).
// Параметры (path, id, rate, period) есть только здесь — их нет в set().
// Возвращает состояние, готовое к fillChain, или nullptr.
void* makeClapKernelState(const std::string& path, const std::string& pluginId,
                          int sampleRate, int period, std::string* error);

// Экземпляр плагина, обёрнутый состоянием узла. nullptr — состояние не CLAP.
// Нужен API для чтения/записи параметров и сохранения plugin state.
Instance* instanceOf(void* state) noexcept;

} // namespace mixg::clap
