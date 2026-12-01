// MIX.G — логика соло (RT-поток, без аллокаций).
//
// Солирование — это не «убрать остальные», а «приглушить остальные»:
//      attn(node) = node.solo ?                             1.0
//                 : soloCount > 0 ?                          dbToLin(soloMuteDb)
//                 :                                          1.0
//
// Принципы (по мотивам Ardour MuteMaster):
//   * соло СЧИТАЕТСЯ (soloCount), а не флагуется — два соло не отменяют друг друга;
//   * приглушается и стрип, и шина; parent-шина не пропускает приглушённое;
//   * приглушение плавное (ramp в вызывающем коде), без щелчка;
//   * приоритет: mute сильнее соло (явный mute не выключается соло);
//   * шина приглушается чужим соло, но соло шины НЕ соло-ит её содержимое
//     (традиционное поведение консолей, так же в Ardour без solo-isolate).
#pragma once

#include "core/Dsp.h"
#include "plan/PlanNodes.h"

namespace mixg {

// Коэффициент приглушения узла. 1.0 — звучит как есть.
inline float soloAttenuation(bool nodeSolo, int soloCount, float soloMuteDb) noexcept {
    if (nodeSolo) return 1.0f;
    if (soloCount <= 0) return 1.0f;
    return dbToLin(soloMuteDb);
}

inline float stripSoloAttenuation(const StripNodeState& s,
                                  int soloCount, float soloMuteDb) noexcept {
    return soloAttenuation(s.solo.load(std::memory_order_relaxed) != 0, soloCount, soloMuteDb);
}

inline float busSoloAttenuation(const BusNodeState& b,
                                int soloCount, float soloMuteDb) noexcept {
    return soloAttenuation(b.solo.load(std::memory_order_relaxed) != 0, soloCount, soloMuteDb);
}

} // namespace mixg
