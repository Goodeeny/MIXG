#include "control/SessionStore.h"

#include "control/Session.h"
#include "control/Recorder.h"
#include "plan/KernelRegistry.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>

#include <nlohmann/json.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

namespace mixg {
namespace {

using json = nlohmann::json;
namespace fs = std::filesystem;

// Формат меняется только вместе с loader'ом. Старые файлы читаются, новые
// пишутся с текущей версией; несовпадение мажора — явный отказ.
// proto 2: в выходной матрице у шин и AUX по два слота (L/R).
constexpr int kProto = 2;

float v(const Param& p) noexcept { return p.value.load(std::memory_order_relaxed); }
bool  f(const std::atomic<uint8_t>& a) noexcept { return a.load(std::memory_order_relaxed) != 0; }

json slotToJson(const SlotModel& s) {
    json j;
    j["type"]   = s.type;
    j["bypass"] = f(s.bypass);
    const int n = s.valueCount.load(std::memory_order_relaxed);
    if (n > 0) {
        json vals = json::array();
        for (int k = 0; k < n; ++k) vals.push_back(v(s.values[k]));
        j["values"] = vals;
    }
    // Сайдчейн слота: без этого он сбрасывался при сохранении/загрузке
    // сессии. OFF (enabled=false) — не пишем, чтобы не раздувать файл.
    const bool scOn = f(s.scEnabled);
    if (scOn || s.scSource.load(std::memory_order_relaxed) >= 0) {
        j["sc"] = {
            { "enabled",  scOn },
            { "source",   s.scSource.load(std::memory_order_relaxed) },
            { "domain",   s.scDomain.load(std::memory_order_relaxed) },
            { "key_mode", s.scKeyMode.load(std::memory_order_relaxed) },
            { "key_freq", v(s.scKeyFreq) },
            { "key_q",    v(s.scKeyQ) },
            { "gain_db",  v(s.scGainDb) }
        };
    }
    return j;
}


// CLAP-состояния: { "<slot>": "<base64>" } для одного узла. Пустой объект —
// нет плагинов (нативные ядра хранят всё в values и состояния не имеют).
json pluginStates(const Session& session_, const std::string& kind, int ch) {
    json out = json::object();
    for (int i = 0; i < kMaxSlots; ++i) {
        const std::string b64 = session_.pluginStateBase64(kind, ch, i);
        if (!b64.empty()) out[std::to_string(i)] = b64;
    }
    return out;
}

json slotsToJson(const ModelArray<SlotModel, kMaxSlots>& slots, int count) {
    json arr = json::array();
    for (int i = 0; i < count; ++i) arr.push_back(slotToJson(slots[i]));
    return arr;
}

void slotFromJson(const json& j, SlotModel& s) {
    s.type   = j.value("type", "");
    s.bypass.store(j.value("bypass", false) ? 1 : 0);
    int n = 0;
    if (j.contains("values") && j["values"].is_array()) {
        for (const auto& x : j["values"]) {
            if (n >= kMaxKernelParams) break;
            s.values[n++].value.store(x.get<float>(), std::memory_order_relaxed);
        }
    }
    // Миграция старых сессий под текущие пределы ядер: EQ8 — gain ±24
    // (было ±36), order 0..2 (было 0..3 с 18 дБ/окт). Иначе UI-select
    // не покажет значение (3 вне списка 0..2) и полоса «пропадёт».
    if (s.type == "eq8") {
        auto clampAt = [&](int idx, float lo, float hi) {
            if (idx < n) {
                float x = s.values[idx].value.load(std::memory_order_relaxed);
                x = std::clamp(x, lo, hi);
                s.values[idx].value.store(x, std::memory_order_relaxed);
            }
        };
        for (int b = 0; b < 8; ++b) {
            clampAt(b * 6 + 1, -24.f, 24.f);   // gain
            clampAt(b * 6 + 5, 0.f, 2.f);      // order
        }
        clampAt(48 + 1, -24.f, 24.f);          // dyn_gain
    }
    // Миграция расширения ядра: в старой сессии могло быть сохранено меньше
    // параметров, чем n_params ядра сейчась (напр. ampsim добавил dry/wet →
    // 8→10, svtpreamp 6→8). Иначе POST /api/slot/param отбросит новые
    // параметры (par >= valueCount → 400), и Dry/Wet не работают.
    if (const KernelDesc* kd = findNativeKernel(s.type.c_str())) {
        const int np = std::min<int>(kd->n_params, kMaxKernelParams);
        if (np > n) {
            for (int q = n; q < np; ++q)
                s.values[q].value.store(kd->params[q].def, std::memory_order_relaxed);
            n = np;
        }
    }
    s.valueCount.store(static_cast<uint8_t>(n), std::memory_order_relaxed);
    // Сайдчейн слота (нет в старых сессиях → OFF по умолчанию).
    s.resetSidechain();
    if (j.contains("sc") && j["sc"].is_object()) {
        const auto& sc = j["sc"];
        const bool on = sc.value("enabled", false);
        s.scEnabled.store(on ? 1 : 0, std::memory_order_relaxed);
        s.scSource.store(on ? sc.value("source", -1) : -1, std::memory_order_relaxed);
        s.scDomain.store(static_cast<uint8_t>(on ? sc.value("domain", kScDomainNone)
                                                 : kScDomainNone), std::memory_order_relaxed);
        s.scKeyMode.store(static_cast<uint8_t>(std::clamp(sc.value("key_mode", 0), 0, 3)),
                          std::memory_order_relaxed);
        s.scKeyFreq.value.store(sc.value("key_freq", 1000.0f), std::memory_order_relaxed);
        s.scKeyQ.value.store(sc.value("key_q", 0.7f), std::memory_order_relaxed);
        s.scGainDb.value.store(sc.value("gain_db", 0.0f), std::memory_order_relaxed);
    }
}

void slotsFromJson(const json& arr, ModelArray<SlotModel, kMaxSlots>& slots,
                   std::atomic<uint8_t>& count) {
    int n = 0;
    if (arr.is_array()) {
        for (const auto& x : arr) {
            if (n >= kMaxSlots) break;
            slotFromJson(x, slots[n++]);
        }
    }
    count.store(static_cast<uint8_t>(n), std::memory_order_relaxed);
}

// Посылы: пишем только включённые. Индекс b — единое пространство назначений.
// Панорама посыла хранится рядом (send_pan); pre — признак пре-фейдера.
template <typename M>
json sendsToJson(const M& s) {
    json arr = json::array();
    for (int b = 0; b < kMaxSends; ++b) {
        const float level = v(s.sends[b]);
        if (level <= kSilenceDb) continue;
        arr.push_back({ { "dest", b }, { "level_db", level },
                        { "pre", f(s.sendPre[b]) },
                        { "send_pan", v(s.sendPan[b]) } });
    }
    return arr;
}

// Читает посылы из сохранённого снимка. Для сабгрупп и FX валиден
// только диапазон AUX (правило маршрутизации), остальное игнорируется.
template <typename M>
void sendsFromJson(const json& arr, M& s, int loDest, int hiDest) {
    for (int b = 0; b < kMaxSends; ++b) {
        s.sends[b].value.store(kSendOffDb, std::memory_order_relaxed);
        s.sendPre[b].store(0, std::memory_order_relaxed);
        s.sendPan[b].value.store(0.0f, std::memory_order_relaxed);
    }
    if (!arr.is_array()) return;
    for (const auto& x : arr) {
        const int dest = x.value("dest", -1);
        if (dest < loDest || dest >= hiDest) continue;
        s.sends[dest].value.store(x.value("level_db", kSendOffDb), std::memory_order_relaxed);
        s.sendPre[dest].store(x.value("pre", false) ? 1 : 0, std::memory_order_relaxed);
        s.sendPan[dest].value.store(x.value("send_pan", 0.0f), std::memory_order_relaxed);
    }
}

} // namespace

SessionStore::SessionStore(Session& session) : session_(session) {}

std::string SessionStore::defaultDir() {
    if (const char* env = std::getenv("MIXG_SESSIONS")) return env;
    if (const char* home = std::getenv("HOME")) return std::string(home) + "/.config/mixg/sessions";
    return "./sessions";
}

std::vector<std::string> SessionStore::list(const std::string& dir) {
    std::vector<std::string> out;
    std::error_code ec;
    if (!fs::exists(dir, ec)) return out;
    for (const auto& e : fs::directory_iterator(dir, ec)) {
        if (!e.is_regular_file() || e.path().extension() != ".json") continue;
        out.push_back(e.path().stem().string());
    }
    return out;
}

bool SessionStore::save(const std::string& path, std::string& error,
                        const nlohmann::json* layout) const {
    EngineModel& m = session_.model();

    // Раскладка UI — непрозрачный документ: движок его только хранит.
    json layoutToKeep;
    bool haveLayout = (layout != nullptr);
    if (haveLayout) layoutToKeep = *layout;
    else {
        // Сохраняем уже имеющуюся раскладку, чтобы сохранение «только звука»
        // не стирало вид. Отсутствующий/битый файл — просто без раскладки.
        std::ifstream in(path);
        if (in) {
            try {
                json old;
                in >> old;
                if (old.contains("ui_layout")) { layoutToKeep = old["ui_layout"]; haveLayout = true; }
            } catch (const std::exception&) { /* старый файл бит — пишём заново */ }
        }
    }

    json j;
    j["proto"]      = kProto;
    j["sampleRate"] = m.sampleRate;
    j["period"]     = m.period;

    // --- Каналы ---
    json strips = json::array();
    for (int i = 0; i < m.stripCount.load(); ++i) {
        const StripModel& s = m.strips[static_cast<size_t>(i)];
        if (!f(s.active)) continue;
        strips.push_back({
            { "id", i }, { "name", s.name },
            { "input", s.physInput.load(std::memory_order_relaxed) },
            { "input_r", s.physInputR.load(std::memory_order_relaxed) },
            { "stereo", !!s.stereo.load(std::memory_order_relaxed) },
            { "fader_db", v(s.faderDb) }, { "pan", v(s.pan) },
            { "trim_db", v(s.trimDb) },
            { "input_db", v(s.inputDb) },
            { "input_delay_ms", v(s.inputDelayMs) },
            { "mute", f(s.mute) }, { "solo", f(s.solo) }, { "phase", f(s.phase) },
            { "main", f(s.mainSend) },
            { "group", s.groupAssign.load(std::memory_order_relaxed) },
            { "mute_group", s.muteGroup.load(std::memory_order_relaxed) },
            { "sends", sendsToJson(s) },
            { "slots", slotsToJson(s.slots, s.slotCount.load()) },
            { "plugin_state", pluginStates(session_, "strip", i) }
        });
    }
    j["strips"] = std::move(strips);

    // --- Сабгруппы ---
    json buses = json::array();
    for (int b = 0; b < m.busCount.load(); ++b) {
        const BusModel& x = m.buses[static_cast<size_t>(b)];
        buses.push_back({
            { "id", b }, { "name", x.name },
            { "fader_db", v(x.faderDb) }, { "pan", v(x.pan) },
            { "mute", f(x.mute) }, { "solo", f(x.solo) },
            { "mute_group", x.muteGroup.load(std::memory_order_relaxed) },
            { "out_target", x.outTarget.load(std::memory_order_relaxed) },
            { "add_to_master", f(x.addToMaster) },
            { "sends", sendsToJson(x) },
            { "slots", slotsToJson(x.slots, x.slotCount.load()) },
            { "plugin_state", pluginStates(session_, "bus", b) }
        });
    }
    j["buses"] = std::move(buses);

    // --- AUX (мониторы) ---
    json auxes = json::array();
    for (int a = 0; a < m.auxCount.load(); ++a) {
        const AuxModel& x = m.auxes[static_cast<size_t>(a)];
        auxes.push_back({
            { "id", a }, { "name", x.name },
            { "fader_db", v(x.faderDb) }, { "pan", v(x.pan) },
            { "mute", f(x.mute) }, { "mute_group", x.muteGroup.load(std::memory_order_relaxed) },
            { "post_master", f(x.postMaster) },
            { "matrix_src", static_cast<int>(x.matrixSrc.load(std::memory_order_relaxed)) },
            { "stereo", f(x.stereo) },
            { "slots", slotsToJson(x.slots, x.slotCount.load()) },
            { "plugin_state", pluginStates(session_, "aux", a) }
        });
    }
    j["auxes"] = std::move(auxes);

    // --- FX ---
    json fx = json::array();
    for (int k = 0; k < m.fxCount.load(); ++k) {
        const FxModel& x = m.fx[static_cast<size_t>(k)];
        fx.push_back({
            { "id", k }, { "name", x.name },
            { "fader_db", v(x.faderDb) }, { "pan", v(x.pan) }, { "dry_db", v(x.dryDb) },
            { "mute", f(x.mute) }, { "mute_group", x.muteGroup.load(std::memory_order_relaxed) },
            { "to_master", f(x.toMaster) },
            { "solo", f(x.solo) },
            { "sends", sendsToJson(x) },
            { "slots", slotsToJson(x.slots, x.slotCount.load()) },
            { "plugin_state", pluginStates(session_, "fx", k) }
        });
    }
    j["fx"] = std::move(fx);

    // --- Выходы: какие источники на какой физический канал ---
    json outs = json::array();
    for (int o = 0; o < m.outCount.load(); ++o) {
        const OutputModel& x = m.outs[static_cast<size_t>(o)];
        json src = json::array();
        for (int i = 0; i < kMaxOutSrc; ++i)
            if (f(x.enabled[i])) src.push_back(i);
        outs.push_back({
            { "id", o }, { "phys", x.physOutput.load(std::memory_order_relaxed) },
            { "active", f(x.active) }, { "sources", src },
            { "delay_ms", v(x.delayMs) }
        });
    }
    j["outputs"] = std::move(outs);

    // --- Мастер ---
    j["master"] = {
        { "gain_db", v(m.master.gainDb) },
        { "pan", v(m.master.pan) },
        { "limiter_db", v(m.master.limiterThresh) },
        { "solo_mute_db", m.master.soloAttnDb.load(std::memory_order_relaxed) }
    };

    if (haveLayout) j["ui_layout"] = std::move(layoutToKeep);

    // Источники записи рекордера — часть сцены (какие каналы/шины пишутся).
    // Коды источников; при загрузке они валидируются по числу активных
    // сущностей (как и в API).
    {
        json rs = json::array();
        for (const auto& s : session_.recorder().sources()) rs.push_back(s.code);
        j["recorder_sources"] = std::move(rs);
    }

    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    std::ofstream out(path);
    if (!out) {
        error = "cannot open " + path;
        return false;
    }
    out << j.dump(2) << "\n";
    return static_cast<bool>(out);
}

bool SessionStore::load(const std::string& path, std::string& error) {
    std::ifstream in(path);
    if (!in) {
        error = "not found: " + path;
        return false;
    }

    json j;
    try {
        in >> j;
    } catch (const std::exception& e) {
        error = std::string("invalid json: ") + e.what();
        return false;
    }

    // proto 1 (до парных слотов L/R) читается: его индексы источников
    // выходов переводятся в новый расклад при разборе outputs (см. ниже).
    const int proto = j.value("proto", 0);
    if (proto != kProto && proto != 1) {
        error = "unsupported session proto " + std::to_string(proto) +
                " (expected " + std::to_string(kProto) + ")";
        return false;
    }

    // Бэкап текущего состояния — как в livemixer: загрузка всегда обратима.
    {
        std::string ignored;
        save(path + ".bak", ignored);
    }

    EngineModel& m = session_.model();

    // Сброс всего, что ниже будет восстановлено: загрузка — не «наложение».
    m.stripCount.store(0);
    m.busCount.store(0);
    m.auxCount.store(0);
    m.fxCount.store(0);
    m.outCount.store(0);
    for (int i = 0; i < kMaxOuts; ++i) {
        auto& o = m.outs[static_cast<size_t>(i)];
        o.active.store(0);
        o.physOutput.store(-1);
        for (int e = 0; e < kMaxOutSrc; ++e) o.enabled[e].store(0);
    }
    for (int i = 0; i < kMaxStrips; ++i) {
        auto& s = m.strips[static_cast<size_t>(i)];
        s.active.store(0);
        s.slotCount.store(0);
        s.name.clear();
        s.physInput.store(-1);
        s.physInputR.store(-1);
        s.stereo.store(0);
        s.groupAssign.store(-1);
        s.mainSend.store(1);
        for (int b = 0; b < kMaxSends; ++b) {
            s.sends[b].value.store(kSendOffDb);
            s.sendPre[b].store(0);
        }
    }

    int maxStrip = -1;
    if (j.contains("strips") && j["strips"].is_array()) {
        for (const auto& x : j["strips"]) {
            const int id = x.value("id", -1);
            if (id < 0 || id >= kMaxStrips) continue;
            StripModel& s = m.strips[static_cast<size_t>(id)];
            s.name = x.value("name", "CH " + std::to_string(id + 1));
            s.physInput.store(x.value("input", -1));
            s.physInputR.store(x.value("input_r", -1));
            s.stereo.store(x.value("stereo", false) ? 1 : 0);
            s.faderDb.value.store(x.value("fader_db", 0.0f));
            s.pan.value.store(x.value("pan", 0.0f));
            s.trimDb.value.store(x.value("trim_db", 0.0f));
            s.inputDb.value.store(x.value("input_db", 0.0f));
            s.inputDelayMs.value.store(x.value("input_delay_ms", 0.0f));
            s.mute.store(x.value("mute", false) ? 1 : 0);
            s.solo.store(x.value("solo", false) ? 1 : 0);
            s.phase.store(x.value("phase", false) ? 1 : 0);
            s.mainSend.store(x.value("main", true) ? 1 : 0);
            s.groupAssign.store(x.value("group", -1));
            s.muteGroup.store(x.value("mute_group", -1));

            sendsFromJson(x.value("sends", json()), s, 0, kMaxSends);
            if (x.contains("slots")) slotsFromJson(x["slots"], s.slots, s.slotCount);
            s.active.store(1);
            maxStrip = std::max(maxStrip, id);
        }
    }
    m.stripCount.store(maxStrip + 1);

    int maxBus = -1;
    if (j.contains("buses") && j["buses"].is_array()) {
        for (const auto& x : j["buses"]) {
            const int id = x.value("id", -1);
            if (id < 0 || id >= kMaxBuses) continue;
            BusModel& b = m.buses[static_cast<size_t>(id)];
            b.name = x.value("name", "BUS " + std::to_string(id + 1));
            b.faderDb.value.store(x.value("fader_db", 0.0f));
            b.pan.value.store(x.value("pan", 0.0f));
            b.mute.store(x.value("mute", false) ? 1 : 0);
            b.solo.store(x.value("solo", false) ? 1 : 0);
            b.muteGroup.store(x.value("mute_group", -1));
            b.outTarget.store(x.value("out_target", 0));
            b.addToMaster.store(x.value("add_to_master", true) ? 1 : 0);
            sendsFromJson(x.value("sends", json()), b, kAuxBase, kFxBase);  // только AUX
            if (x.contains("slots")) slotsFromJson(x["slots"], b.slots, b.slotCount);
            b.active.store(1);
            maxBus = std::max(maxBus, id);
        }
    }
    m.busCount.store(maxBus + 1);

    int maxAux = -1;
    if (j.contains("auxes") && j["auxes"].is_array()) {
        for (const auto& x : j["auxes"]) {
            const int id = x.value("id", -1);
            if (id < 0 || id >= kMaxAuxes) continue;
            AuxModel& a = m.auxes[static_cast<size_t>(id)];
            a.name = x.value("name", "AUX " + std::to_string(id + 1));
            a.faderDb.value.store(x.value("fader_db", 0.0f));
            a.pan.value.store(x.value("pan", 0.0f));
            a.mute.store(x.value("mute", false) ? 1 : 0);
            a.muteGroup.store(x.value("mute_group", -1));
            a.postMaster.store(x.value("post_master", false) ? 1 : 0);
            a.matrixSrc.store(static_cast<uint8_t>(std::clamp(x.value("matrix_src", 0), 0, 2)));
            a.stereo.store(x.value("stereo", false) ? 1 : 0);
            if (x.contains("slots")) slotsFromJson(x["slots"], a.slots, a.slotCount);
            a.active.store(1);
            maxAux = std::max(maxAux, id);
        }
    }
    m.auxCount.store(maxAux + 1);

    int maxFx = -1;
    if (j.contains("fx") && j["fx"].is_array()) {
        for (const auto& x : j["fx"]) {
            const int id = x.value("id", -1);
            if (id < 0 || id >= kMaxFx) continue;
            FxModel& k = m.fx[static_cast<size_t>(id)];
            k.name = x.value("name", "FX " + std::to_string(id + 1));
            k.faderDb.value.store(x.value("fader_db", 0.0f));
            k.pan.value.store(x.value("pan", 0.0f));
            k.dryDb.value.store(x.value("dry_db", kSendOffDb));
            k.mute.store(x.value("mute", false) ? 1 : 0);
            k.muteGroup.store(x.value("mute_group", -1));
            k.solo.store(x.value("solo", false) ? 1 : 0);
            k.toMaster.store(x.value("to_master", true) ? 1 : 0);
            sendsFromJson(x.value("sends", json()), k, kAuxBase, kFxBase);  // только AUX
            if (x.contains("slots")) slotsFromJson(x["slots"], k.slots, k.slotCount);
            k.active.store(1);
            maxFx = std::max(maxFx, id);
        }
    }
    m.fxCount.store(maxFx + 1);

    // Выходы: «sources» — плоские индексы источников (PlanMatrix.h).
    // Старые сессии (до парных слотов L/R) писали: 2+b = шина, 2+B+a = AUX.
    // Их индексы переводятся в новый расклад (слот L = 2+2b / 2+2B+2a).
    if (j.contains("outputs") && j["outputs"].is_array()) {
        int maxOut = 0;
        for (const auto& x : j["outputs"]) {
            const int id = x.value("id", -1);
            if (id < 0 || id >= kMaxOuts) continue;
            OutputModel& o = m.outs[static_cast<size_t>(id)];
            o.physOutput.store(x.value("phys", id));
            o.active.store(x.value("active", true) ? 1 : 0);
            o.delayMs.value.store(x.value("delay_ms", 0.0f));
            for (int i = 0; i < kMaxOutSrc; ++i) o.enabled[i].store(0);
            if (x.contains("sources") && x["sources"].is_array()) {
                for (const auto& src : x["sources"]) {
                    const int i = src.get<int>();
                    if (i < 0) continue;
                    // Старый индекс шины/AUX (2+b / 2+B+a) — переводим в слот L
                    // нового расклада: у шин/AUX теперь по два слота (L/R).
                    // Ориентируемся на версию протокола: старый протокол
                    // (proto=1) не знал парных слотов.
                    int mapped = i;
                    if (j.value("proto", 1) < 2) {
                        if (i >= 2 && i < 2 + kMaxBuses) mapped = outSrcBusL(i - 2);
                        else if (i >= 2 + kMaxBuses && i < 2 + kMaxBuses + kMaxAuxes)
                            mapped = outSrcAuxL(i - (2 + kMaxBuses));
                        else mapped = -1;   // за пределами матрицы (старый моно-мастер и т.п.)
                    }
                    if (mapped >= 0 && mapped < kMaxOutSrc) o.enabled[mapped].store(1);
                }
            }
            if (id + 1 > maxOut) maxOut = id + 1;
        }
        // Модель стартует пустой (outCount=0) — без этого openDevice/повторный
        // save не увидят восстановленные выходы (save итерирует outCount).
        m.outCount.store(maxOut);
    }
    // Физические выходы — всегда по числу каналов устройства (сцена хранит
    // только свой патч; недостающие выходы добиваются).
    session_.ensureOutputsForDevice(session_.status().outCh);

    if (j.contains("master") && j["master"].is_object()) {
        const auto& mm = j["master"];
        m.master.gainDb.value.store(mm.value("gain_db", 0.0f));
        m.master.pan.value.store(mm.value("pan", 0.0f));
        m.master.limiterThresh.value.store(mm.value("limiter_db", 0.0f));
        m.master.soloAttnDb.store(mm.value("solo_mute_db", -12.0f));
    }

    // Источники записи из сцены. Старые сцены (без поля) оставляют
    // текущий набор как есть. Коды несуществующих в этой сцене объектов
    // (канал уже удалён, шины нет) отфильтровываются.
    if (j.contains("recorder_sources") && j["recorder_sources"].is_array()) {
        std::vector<int> codes;
        for (const auto& x : j["recorder_sources"]) {
            if (x.is_number_integer()) codes.push_back(x.get<int>());
        }
        session_.recorder().setSources(recSourcesFromCodes(m, codes));
        session_.recorderSyncCodes();
    }

    // CLAP-состояния применяются ПОСЛЕ пересборки: до неё живого экземпляра
    // плагина ещё нет. Несколько проходов — плагины грузятся не мгновенно.
    pendingStates_.clear();
    auto collect = [&](const json& arr, const char* kind) {
        if (!arr.is_array()) return;
        for (const auto& x : arr) {
            const int id = x.value("id", -1);
            if (id < 0 || !x.contains("plugin_state") || !x["plugin_state"].is_object()) continue;
            for (auto it = x["plugin_state"].begin(); it != x["plugin_state"].end(); ++it) {
                pendingStates_.push_back({ kind, id, std::atoi(it.key().c_str()), it.value().get<std::string>() });
            }
        }
    };
    collect(j.contains("strips") ? j["strips"] : json::array(), "strip");
    collect(j.contains("buses")  ? j["buses"]  : json::array(), "bus");
    collect(j.contains("auxes")  ? j["auxes"]  : json::array(), "aux");
    collect(j.contains("fx")     ? j["fx"]     : json::array(), "fx");
    m.bumpRevision();
    // Плагины живут в опубликованном плане. Ждём, пока control-поток
    // опубликует план с новой раскладкой, и только тогда кладём состояния —
    // иначе они попадут в старые экземпляры (или в никакие).
    const uint64_t wantRev = m.revision.load(std::memory_order_relaxed);
    session_.requestRecompile();
    for (int i = 0; i < 100; ++i) {
        const Plan* p = session_.plan();
        if (p && p->revision >= wantRev) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    // Немного запаса: публикация и гонка с RT-потоком.
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    applyPendingPluginStates();
    return true;
}

void SessionStore::applyPendingPluginStates() {
    if (pendingStates_.empty()) return;
    // Экземпляры живут в опубликованном плане. План уже пересобран вызовом
    // requestRecompile() в load(), поэтому просто ждём его появления и
    // применяем без дополнительных пересборок: иначе каждый проход создавал
    // бы новый экземпляр плагина и состояние не успевало к нему попасть.
    for (int attempt = 0; attempt < 40 && !pendingStates_.empty(); ++attempt) {
        auto it = pendingStates_.begin();
        while (it != pendingStates_.end()) {
            if (session_.setPluginStateBase64(it->kind, it->entity, it->slot, it->b64))
                it = pendingStates_.erase(it);
            else
                ++it;
        }
        if (pendingStates_.empty()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    pendingStates_.clear();
}

bool SessionStore::readLayout(const std::string& path, nlohmann::json& out,
                              std::string& error) const {
    std::ifstream in(path);
    if (!in) {
        error = "not found: " + path;
        return false;
    }
    try {
        json j;
        in >> j;
        if (!j.contains("ui_layout")) {
            error = "no ui_layout in " + path;
            return false;
        }
        out = j["ui_layout"];
        return true;
    } catch (const std::exception& e) {
        error = std::string("invalid json: ") + e.what();
        return false;
    }
}

} // namespace mixg
