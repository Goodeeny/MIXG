// MIX.G — native-ядро: гейт (порог, диапазон, огибающая, hold, зона, гистерезис,
// sidechain-фильтр). Перенос логики из livemixer (src/dsp/Gate) на контракт Kernel.
//
// Ключевые отличия от наивного гейта (см. livemixer, как в LSP Gate):
//   * ДВУХКУРСОВЫЙ гистерезис: открываемся по кривой [thr*(1-zone) .. thr],
//     закрываемся по кривой [thr*(1-hyst)*(1-zone) .. thr*(1-hyst)].
//   * Мягкая зона: усиление интерполируется в ЛОГ-домене (без ступеньки).
//   * Порог по РАЗОМКНУТОМУ сигналу: env на атаке берётся мгновенно (key > env),
//     на спаде — через release-коэффициент.
//   * hold удерживает открытое состояние перед началом закрытия.
//   * Детектор: моно-сумма (L+R)*0.5 или внешний ключ (sidechain).
//   * dry/wet: out = in*dry + in*gateGain*wet (как в компрессоре comp).
#pragma once

#include "dsp/Kernel.h"

namespace mixg::dsp {

namespace gateparam {
constexpr int kThreshold = 0;
constexpr int kRange     = 1;
constexpr int kAttack    = 2;
constexpr int kRelease   = 3;
constexpr int kHold      = 4;
constexpr int kZone      = 5;   // 0..1 — ширина мягкой зоны открытия
constexpr int kHyst      = 6;   // 0..1 — гистерезис закрытия
constexpr int kDry       = 7;   // dry/wet: dry, дБ (-80 = выкл)
constexpr int kWet       = 8;   // dry/wet: wet, дБ (0 = unity)
constexpr int kNumParams = 9;

// Индексы метро-выходов (read-only).
constexpr int kMeterGr   = 0;   // закрытие гейта, дБ (<= 0)
constexpr int kMeterEnv  = 1;   // огибающая входа, дБ
constexpr int kMeterOpen = 2;   // 1 = открыт, 0 = закрыт
constexpr int kMeterIn   = 3;   // уровень входа, дБ
constexpr int kMeterSc   = 4;   // уровень ключа (сайдчейна), дБ
constexpr int kMeterOut  = 5;   // уровень выхода, дБ
constexpr int kNumMeters = 6;
} // namespace gateparam

const KernelDesc& gateDesc();

} // namespace mixg::dsp
