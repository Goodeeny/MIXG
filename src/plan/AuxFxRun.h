// MIX.G — исполнение AUX-шин (мониторы) и FX-каналов. Внутренний модуль плана.
//
// AUX:   посылы стрипов → цепочка → фейдер → (опц. master) + физический выход.
// FX:    посылы стрипов → цепочка → фейдер → wet в master (+ опц. dry).
// PDC задаётся заранее компилятором: RT-поток её только применяет.
#pragma once

#include "plan/PlanNodes.h"
#include "plan/StripRun.h"

namespace mixg::detail {

// AUX: результат уходит только в физические выходы через матрицу (в master
// НИКОГДА не возвращается). feedFromMaster=true — «режим матрицы»: питается
// сигналом мастера (post-master).
void runAux(AuxNodeState& a, float* masterL, float* masterR, int frames,
            bool feedFromMaster = false,
            std::atomic<uint32_t>* groupMask = nullptr) noexcept;

// FX: результат (wet) и прямой сигнал с dryDb суммируются в master.
// soloAttn — приглушение от чужого соло (1.0 = без приглушения).
void runFx(FxNodeState& f, float* masterL, float* masterR, float soloAttn,
           int frames, const MixTargets* sends,
           std::atomic<uint32_t>* groupMask) noexcept;

void freeAux(AuxNodeState& a) noexcept;
void freeFx(FxNodeState& f) noexcept;

} // namespace mixg::detail
