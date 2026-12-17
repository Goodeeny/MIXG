// MIX.G — глобальный темп (BPM) для tap-tempo синхронизации эффектов.
//
// Единый источник темпа на весь движок: UI (кнопка TAP) пишет BPM через
// /api/tempo → setTempoBpm(); DSP-ядра (delay/delayfx) читают на RT-потоке
// через tempoBpm() и, если у слота включён sync, вычисляют время задержки
// как долю от доли (1/1..1/16) — без пересборки плана.
//
// Атомик: запись из control-потока, чтение из RT. Безопасно (32-бит float).
#pragma once

#include <atomic>

namespace mixg::dsp {

namespace detail {
// BPM по умолчанию 120 (500 мс на долю) — разумный старт.
inline std::atomic<float>& tempoSlot() {
    static std::atomic<float> bpm{120.0f};
    return bpm;
}
} // namespace detail

inline void setTempoBpm(float bpm) {
    if (!(bpm >= 20.0f && bpm <= 300.0f)) return;   // защита от мусора
    detail::tempoSlot().store(bpm, std::memory_order_relaxed);
}

inline float tempoBpm() {
    return detail::tempoSlot().load(std::memory_order_relaxed);
}

// Множитель доли: 0→1/1, 1→1/2, 2→1/4, 3→1/8, 4→1/16.
inline float beatDividerFactor(int idx) {
    static const float k[] = { 1.0f, 0.5f, 0.25f, 0.125f, 0.0625f };
    if (idx < 0) idx = 0;
    if (idx > 4) idx = 4;
    return k[idx];
}

} // namespace mixg::dsp
