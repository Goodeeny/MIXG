#include "control/EntityOps.h"

#include "control/Session.h"

namespace mixg {

bool removeLastEntity(Session& session, const std::string& kind, std::string& error) {
    EngineModel& m = session.model();

    auto checkIndex = [&](int count, int max) -> bool {
        if (count <= 0) { error = "nothing to remove"; return false; }
        if (count > max) { error = "index out of range"; return false; }
        return true;
    };

    if (kind == "aux") {
        const int n = m.auxCount.load();
        if (!checkIndex(n, kMaxAuxes)) return false;
        const int last = n - 1;
        // Посылы в этот AUX у всех источников больше некуда вести.
        for (int i = 0; i < kMaxStrips; ++i) {
            m.strips[static_cast<size_t>(i)].sends[kAuxBase + last].value.store(kSendOffDb);
            m.strips[static_cast<size_t>(i)].sendPre[kAuxBase + last].store(0);
        }
        // Мониторные выходы: убираем источник (оба слота L/R) из матрицы.
        for (int o = 0; o < kMaxOuts; ++o) {
            m.outs[static_cast<size_t>(o)].enabled[outSrcAuxL(last)].store(0);
            m.outs[static_cast<size_t>(o)].enabled[outSrcAuxR(last)].store(0);
        }
        AuxModel& a = m.auxes[static_cast<size_t>(last)];
        a.active.store(0);
        a.slotCount.store(0);
        a.name.clear();
        m.auxCount.store(last);
        m.bumpRevision();
        session.requestRecompile();
        return true;
    }

    if (kind == "fx") {
        const int n = m.fxCount.load();
        if (!checkIndex(n, kMaxFx)) return false;
        const int last = n - 1;
        for (int i = 0; i < kMaxStrips; ++i) {
            m.strips[static_cast<size_t>(i)].sends[kFxBase + last].value.store(kSendOffDb);
            m.strips[static_cast<size_t>(i)].sendPre[kFxBase + last].store(0);
        }
        FxModel& f = m.fx[static_cast<size_t>(last)];
        f.active.store(0);
        f.slotCount.store(0);
        f.name.clear();
        m.fxCount.store(last);
        m.bumpRevision();
        session.requestRecompile();
        return true;
    }

    if (kind == "bus") {
        const int n = m.busCount.load();
        if (!checkIndex(n, kMaxBuses)) return false;
        const int last = n - 1;

        // Источники, стоявшие в этой группе, уходят прямо в мастер.
        for (int i = 0; i < kMaxStrips; ++i) {
            auto& s = m.strips[static_cast<size_t>(i)];
            if (s.groupAssign.load() == last) s.groupAssign.store(-1);
            s.sends[last].value.store(kSendOffDb);
            s.sendPre[last].store(0);
        }
        // Другие шины, выводившиеся в неё, тоже идут в мастер.
        // outTarget в модели: 0 = мастер, b+1 = шина b.
        for (int b = 0; b < last; ++b) {
            auto& other = m.buses[static_cast<size_t>(b)];
            if (other.outTarget.load() == last + 1) other.outTarget.store(0);
        }
        // Выходы, где эта шина была источником (оба слота L/R).
        for (int o = 0; o < kMaxOuts; ++o) {
            m.outs[static_cast<size_t>(o)].enabled[outSrcBusL(last)].store(0);
            m.outs[static_cast<size_t>(o)].enabled[outSrcBusR(last)].store(0);
        }
        BusModel& b = m.buses[static_cast<size_t>(last)];
        b.active.store(0);
        b.slotCount.store(0);
        b.name.clear();
        m.busCount.store(last);
        m.bumpRevision();
        session.requestRecompile();
        return true;
    }

    if (kind == "strip") {
        // Каналы удаляются по одному (любой индекс — ссылок на индекс канала
        // из других сущностей нет; id в UI = индекс, не сдвигаем его: просто
        // гасим active, а strip/add переиспользует свободный слот).
        int last = -1;
        const int n = m.stripCount.load();
        for (int i = n - 1; i >= 0; --i)
            if (m.strips[static_cast<size_t>(i)].active.load()) { last = i; break; }
        if (last < 0) { error = "nothing to remove"; return false; }
        StripModel& s = m.strips[static_cast<size_t>(last)];
        s.active.store(0);
        s.physInput.store(-1);
        s.physInputR.store(-1);
        s.stereo.store(0);
        s.mute.store(0);
        s.solo.store(0);
        s.slotCount.store(0);
        for (int k = 0; k < kMaxSlots; ++k) {
            s.slots[k].type.clear();
            s.slots[k].pluginId.clear();
            s.slots[k].valueCount.store(0);
        }
        for (int b = 0; b < kMaxSends; ++b) {
            s.sends[b].value.store(kSendOffDb);
            s.sendPre[b].store(0);
        }
        // Пока последний слот пуст — сжимаем счётчик до последнего активного.
        m.stripCount.store(last);
        m.bumpRevision();
        session.requestRecompile();
        return true;
    }

    error = "unknown kind";
    return false;
}

} // namespace mixg
