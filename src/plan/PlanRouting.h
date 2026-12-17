// MIX.G — маршрутизация плана (control-поток).
//
// Строит:
//   * порядок исполнения шин (topological order по «шина → родительская шина»);
//   * карту целей суммирования для каждого стрипа (main + посылы);
//   * адрес назначения каждой шины (мастер или вход другой шины).
//
// Петля в графе шин запрещена (шина не может в итоге прийти в себя);
// при обнаружении петли compile() завершается ошибкой, а не портит звук.
#pragma once

#include "plan/Plan.h"
#include "plan/StripRun.h"

namespace mixg::detail {

// Разложить маршрутизацию по плану. false — в графе шин есть петля.
bool layoutRouting(Plan& plan) noexcept;

// Цели стрипа: адреса, уровни и приглушение соло на один блок.
MixTargets stripTargets(const Plan& plan, int stripId, int soloCount,
                        float soloMuteDb) noexcept;

// Цели сабгруппы (посылы только в AUX) и FX (посылы только в AUX).
MixTargets busSendTargets(const Plan& plan, int busId) noexcept;
MixTargets fxSendTargets(const Plan& plan, int fxId) noexcept;

// Назначение шины: nullptr-пара — уходит никуда (main выключен).
void busDestination(const Plan& plan, int busId, float** destL, float** destR) noexcept;

} // namespace mixg::detail
