// MIX.G — fast-path параметров: запись прямо в параметры опубликованного плана.
//
// Инвариант: изменение параметра НЕ меняет структуру плана и не требует
// пересборки. RT-поток читает значение в начале блока. Так фейдер двигается
// с задержкой одного периода и без работы компилятора.
#pragma once

#include "plan/Model.h"
#include "plan/Plan.h"

#include <cstdlib>
#include <string>

namespace mixg {

// Пересчитать число активных соло. Вызывается после изменения флага solo.
// RT читает soloCount один раз на блок, поэтому пересчёт на control-потоке.
inline void recountSolo(Plan& p) noexcept {
    int n = 0;
    for (int i = 0; i < p.strips.size(); ++i)
        n += p.strips[i].solo.load(std::memory_order_relaxed) ? 1 : 0;
    for (int i = 0; i < p.buses.size(); ++i)
        n += p.buses[i].solo.load(std::memory_order_relaxed) ? 1 : 0;
    for (int i = 0; i < p.fx.size(); ++i)
        n += p.fx[i].solo.load(std::memory_order_relaxed) ? 1 : 0;
    p.master.soloCount.store(n, std::memory_order_relaxed);
}

// Записать параметр в атомик опубликованного плана, если узел существует.
// Возвращает false, если плана ещё нет или индекса нет — тогда значение
// уйдёт в модель и применится при следующей компиляции.
inline bool storeStripParam(Plan* p, int ch, const std::string& name, float v) noexcept {
    if (!p || ch < 0 || ch >= p->strips.size()) return false;
    StripNodeState& s = p->strips[ch];
    if (name == "faderDb")      s.faderDb.store(v, std::memory_order_relaxed);
    else if (name == "trimDb")  s.trimDb.store(v, std::memory_order_relaxed);
    else if (name == "inputDb") s.inputDb.store(v, std::memory_order_relaxed);
    else if (name == "phase")   s.phase.store(v != 0.0f ? 1 : 0, std::memory_order_relaxed);
    else if (name == "pan")     s.pan.store(v, std::memory_order_relaxed);
    else if (name == "mute")    s.mute.store(v != 0.0f ? 1 : 0, std::memory_order_relaxed);
    else if (name == "mainOn")  s.mainOn.store(v != 0.0f ? 1 : 0, std::memory_order_relaxed);
    else if (name == "solo") {
        s.solo.store(v != 0.0f ? 1 : 0, std::memory_order_relaxed);
        recountSolo(*p);
    }
    else if (name.rfind("send", 0) == 0) {
        // "send0".."send15" — уровень посыла в шину N.
        const int b = std::atoi(name.c_str() + 4);
        for (int k = 0; k < s.sendCount; ++k) {
            if (s.sendBus[k] == b) { s.sendDb[k].store(v, std::memory_order_relaxed); return true; }
        }
        return false;
    }
    else return false;
    return true;
}

inline bool storeBusParam(Plan* p, int bus, const std::string& name, float v) noexcept {
    if (!p || bus < 0 || bus >= p->buses.size()) return false;
    BusNodeState& b = p->buses[bus];
    if (name == "faderDb")      b.faderDb.store(v, std::memory_order_relaxed);
    else if (name == "pan")     b.pan.store(v, std::memory_order_relaxed);
    else if (name == "mute")    b.mute.store(v != 0.0f ? 1 : 0, std::memory_order_relaxed);
    else if (name == "solo") {
        b.solo.store(v != 0.0f ? 1 : 0, std::memory_order_relaxed);
        recountSolo(*p);
    }
    else return false;
    return true;
}

inline bool storeAuxParam(Plan* p, int aux, const std::string& name, float v) noexcept {
    if (!p || aux < 0 || aux >= p->auxes.size()) return false;
    AuxNodeState& a = p->auxes[aux];
    if (name == "faderDb")       a.faderDb.store(v, std::memory_order_relaxed);
    else if (name == "pan")      a.pan.store(v, std::memory_order_relaxed);
    else if (name == "mute")     a.mute.store(v != 0.0f ? 1 : 0, std::memory_order_relaxed);
    else if (name == "muteGroup") a.muteGroup.store(v < 0 ? -1 : static_cast<int>(v),
                                                    std::memory_order_relaxed);
    else if (name == "postMaster") a.postMaster.store(v != 0.0f ? 1 : 0, std::memory_order_relaxed);
    else if (name == "matrixSrc") a.matrixSrc.store(static_cast<uint8_t>(
                                                    v < 0 ? 0 : (v > 9 ? 9 : static_cast<int>(v))),
                                                    std::memory_order_relaxed);
    else return false;
    return true;
}

inline bool storeFxParam(Plan* p, int fx, const std::string& name, float v) noexcept {
    if (!p || fx < 0 || fx >= p->fx.size()) return false;
    FxNodeState& f = p->fx[fx];
    if (name == "faderDb")       f.faderDb.store(v, std::memory_order_relaxed);
    else if (name == "pan")      f.pan.store(v, std::memory_order_relaxed);
    else if (name == "dryDb")    f.dryDb.store(v, std::memory_order_relaxed);
    else if (name == "mute")     f.mute.store(v != 0.0f ? 1 : 0, std::memory_order_relaxed);
    else if (name == "muteGroup") f.muteGroup.store(v < 0 ? -1 : static_cast<int>(v),
                                                    std::memory_order_relaxed);
    else if (name == "solo") {
        f.solo.store(v != 0.0f ? 1 : 0, std::memory_order_relaxed);
        recountSolo(*p);
    }
    else if (name == "toMaster") f.toMaster.store(v != 0.0f ? 1 : 0, std::memory_order_relaxed);
    else return false;
    return true;
}

inline bool storeMasterParam(Plan* p, const std::string& name, float v) noexcept {
    if (!p) return false;
    if (name == "gainDb")        p->master.gainDb.store(v, std::memory_order_relaxed);
    else if (name == "pan")      p->master.pan.store(v, std::memory_order_relaxed);
    else if (name == "limiter")  p->master.limiterThresh.store(v, std::memory_order_relaxed);
    else if (name == "emergency") p->master.emergencyMute.store(v != 0.0f ? 1 : 0,
                                                                std::memory_order_relaxed);
    else if (name == "soloMuteDb") p->master.soloMuteDb.store(v, std::memory_order_relaxed);
    else return false;
    return true;
}

inline bool storeMonoMasterParam(Plan* p, const std::string& name, float v) noexcept {
    if (!p) return false;
    if (name == "mode")         p->monoMaster.mode.store(static_cast<int>(v + 0.5f),
                                                          std::memory_order_relaxed);
    else if (name == "gainDb")  p->monoMaster.gainDb.store(v, std::memory_order_relaxed);
    else if (name == "mute")    p->monoMaster.mute.store(v != 0.0f ? 1 : 0, std::memory_order_relaxed);
    else return false;
    return true;
}

} // namespace mixg
