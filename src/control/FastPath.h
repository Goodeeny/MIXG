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

// Записать параметр в атомик опубликованного плана, если узел существует.
// Возвращает false, если плана ещё нет или индекса нет — тогда значение
// уйдёт в модель и применится при следующей компиляции.
inline bool storeStripParam(Plan* p, int ch, const std::string& name, float v) noexcept {
    if (!p || ch < 0 || ch >= p->strips.size()) return false;
    StripNodeState& s = p->strips[ch];
    if (name == "faderDb")      s.faderDb.store(v, std::memory_order_relaxed);
    else if (name == "trimDb")  s.trimDb.store(v, std::memory_order_relaxed);
    else if (name == "pan")     s.pan.store(v, std::memory_order_relaxed);
    else if (name == "mute")    s.mute.store(v != 0.0f ? 1 : 0, std::memory_order_relaxed);
    else if (name == "mainOn")  s.mainOn.store(v != 0.0f ? 1 : 0, std::memory_order_relaxed);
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
    else if (name == "mute")    b.mute.store(v != 0.0f ? 1 : 0, std::memory_order_relaxed);
    else return false;
    return true;
}

inline bool storeMasterParam(Plan* p, const std::string& name, float v) noexcept {
    if (!p) return false;
    if (name == "gainDb")        p->master.gainDb.store(v, std::memory_order_relaxed);
    else if (name == "limiter")  p->master.limiterThresh.store(v, std::memory_order_relaxed);
    else if (name == "emergency") p->master.emergencyMute.store(v != 0.0f ? 1 : 0,
                                                                std::memory_order_relaxed);
    else return false;
    return true;
}

} // namespace mixg
