// MIX.G — общий хелпер посылов (ramp уровня + pan) для шин/FX.
// Повторяет логику StripRun (addRamped/addRampedPan), но для стерео-источника
// (шины/AUX/FX всегда стерео). Уровень/pan читаются из sendDb/sendPan узла.
#pragma once

#include "core/Dsp.h"
#include "plan/StripRun.h"

#include <cmath>

namespace mixg::detail {

// Стерео-источник (Lsrc/Rsrc) → назначение b (стерео или моно).
//   curSend   — сглаженный текущий уровень посыла (обновляется внутри).
//   curPanL/R — сглаженная панорама посыла (обновляется внутри).
//   panInit   — флаг первой инициализации (без рампы панорамы).
inline void mixSendStereo(const MixTargets& t, int b,
                          const float* Lsrc, const float* Rsrc,
                          PFrames n, float& curSend, float to,
                          float* curPanL, float* curPanR, bool& panInit) noexcept {
    if (!Lsrc || !Rsrc) return;
    const float from = curSend;
    if (!t.destL[b]) { curSend = to; return; }

    if (t.destMono[b]) {
        // Моно-назначение: сумма (L+R)/2, панорама не применяется.
        if (from == to) {
            if (to != 0.0f) {
                for (PFrames i = 0; i < n; ++i)
                    t.destL[b][i] += (Lsrc[i] + Rsrc[i]) * 0.5f * to;
            }
        } else {
            const float step = (to - from) / static_cast<float>(n);
            float g = from;
            for (PFrames i = 0; i < n; ++i) {
                g += step;
                t.destL[b][i] += (Lsrc[i] + Rsrc[i]) * 0.5f * g;
            }
        }
        curSend = to;
        return;
    }

    if (!t.destR[b]) { curSend = to; return; }

    // Стерео-назначение: pan посыла раскладывает L/R (equal-power, Ardour).
    constexpr float kScale = -0.831783138f;
    auto law = [](float x) { return x * (kScale * x + 1.0f - kScale); };
    const float pan = t.destPan[b];
    const float pos = (pan + 1.0f) * 0.5f;
    const float tgtL = law(1.0f - pos);
    const float tgtR = law(pos);
    const bool lvlMove = from != to;

    if (!panInit && curPanL && curPanR) {
        *curPanL = tgtL; *curPanR = tgtR; panInit = true;
    }
    const PFrames limit = n < 64 ? n : 64;
    const bool panMove = curPanL && curPanR &&
        (std::fabs(tgtL - *curPanL) > 0.002f || std::fabs(tgtR - *curPanR) > 0.002f);

    const float basePL = curPanL ? *curPanL : tgtL;
    const float basePR = curPanR ? *curPanR : tgtR;

    if (!panMove && !lvlMove) {
        for (PFrames i = 0; i < n; ++i) {
            t.destL[b][i] += Lsrc[i] * basePL;
            t.destR[b][i] += Rsrc[i] * basePR;
        }
        curSend = to;
        return;
    }

    const float stepL = lvlMove ? (to - from) / static_cast<float>(n) : 0.0f;
    const float spL = panMove ? (tgtL - basePL) / static_cast<float>(limit) : 0.0f;
    const float spR = panMove ? (tgtR - basePR) / static_cast<float>(limit) : 0.0f;
    float g = from, pL = basePL, pR = basePR;
    PFrames i = 0;
    for (; i < limit; ++i) {
        g += stepL; pL += spL; pR += spR;
        t.destL[b][i] += Lsrc[i] * (g * pL);
        t.destR[b][i] += Rsrc[i] * (g * pR);
    }
    if (panMove) { *curPanL = tgtL; *curPanR = tgtR; }
    const float fL = curPanL ? *curPanL : tgtL;
    const float fR = curPanR ? *curPanR : tgtR;
    for (; i < n; ++i) {
        g += stepL;
        t.destL[b][i] += Lsrc[i] * (g * fL);
        t.destR[b][i] += Rsrc[i] * (g * fR);
    }
    curSend = to;
}

} // namespace mixg::detail
