#include "plan/StripRun.h"

#include "core/Dsp.h"

#include <cmath>
#include <cstring>

namespace mixg::detail {

namespace {

constexpr float kPi = 3.14159265f;

// Прогон цепочки вставок in-place.
inline void runChain(ChainNode* chain, int count, float* L, float* R, PFrames n) noexcept {
    for (int k = 0; k < count; ++k) {
        ChainNode& node = chain[k];
        if (!node.valid() || node.bypass.load(std::memory_order_relaxed)) continue;
        ScParams sc{};
        node.desc->process(node.state, L, R, n, sc);
    }
}

} // namespace

void runStrip(StripNodeState& s,
              const float* input,
              float* masterL, float* masterR,
              int frames) noexcept {
    if (!input || !s.preL || !s.preR || !s.postL || !s.postR) return;
    const PFrames n = static_cast<PFrames>(frames);

    // Вход → pre (с физ. задержкой входа).
    if (s.inputDelay.L.delay > 0) {
        std::memcpy(s.preL, input, sizeof(float) * n);
        std::memcpy(s.preR, input, sizeof(float) * n);
        s.inputDelay.process(s.preL, s.preR, n);
    } else {
        for (PFrames i = 0; i < n; ++i) { s.preL[i] = input[i]; s.preR[i] = input[i]; }
    }

    // Снимок параметров: одно чтение на блок.
    const float faderDb = s.faderDb.load(std::memory_order_relaxed);
    const float trimDb  = s.trimDb.load(std::memory_order_relaxed);
    const float pan     = s.pan.load(std::memory_order_relaxed);
    const float mute    = s.mute.load(std::memory_order_relaxed) ? 0.0f : 1.0f;

    if (trimDb != 0.0f) {
        const float g = dbToLin(trimDb);
        for (PFrames i = 0; i < n; ++i) { s.preL[i] *= g; s.preR[i] *= g; }
    }

    runChain(s.chain, s.chainCount, s.preL, s.preR, n);

    // Fader + pan + mute: линейный ramp между блоками по каждому из трёх.
    const float g   = dbToLin(faderDb);
    const float ang = (pan + 1.0f) * 0.25f * kPi;
    const float tL  = g * std::cos(ang);
    const float tR  = g * std::sin(ang);

    const float invN = 1.0f / static_cast<float>(n);
    const float dL = (tL - s.curGainL) * invN;
    const float dR = (tR - s.curGainR) * invN;
    const float dM = (mute - s.curMute) * invN;
    float gl = s.curGainL, gr = s.curGainR, gm = s.curMute;
    for (PFrames i = 0; i < n; ++i) {
        gl += dL;
        gr += dR;
        gm += dM;
        s.postL[i] = s.preL[i] * gl * gm;
        s.postR[i] = s.preR[i] * gr * gm;
    }
    s.curGainL = tL;
    s.curGainR = tR;
    s.curMute  = mute;

    // PDC.
    if (s.pdc.L.delay > 0) s.pdc.process(s.postL, s.postR, n);

    // В мастер.
    mixNoGain(masterL, s.postL, n);
    mixNoGain(masterR, s.postR, n);
}

void freeStrip(StripNodeState& s) noexcept {
    delete[] s.preL;   s.preL = nullptr;
    delete[] s.preR;   s.preR = nullptr;
    delete[] s.postL;  s.postL = nullptr;
    delete[] s.postR;  s.postR = nullptr;

    delete[] s.inputDelay.L.buf; s.inputDelay.L.buf = nullptr;
    delete[] s.inputDelay.R.buf; s.inputDelay.R.buf = nullptr;
    delete[] s.pdc.L.buf;        s.pdc.L.buf = nullptr;
    delete[] s.pdc.R.buf;        s.pdc.R.buf = nullptr;

    for (int k = 0; k < s.chainCount; ++k) {
        if (s.chain[k].state) {
            ::operator delete(s.chain[k].state, std::align_val_t(16));
            s.chain[k].state = nullptr;
        }
        s.chain[k].desc = nullptr;
    }
    s.chainCount = 0;
}

} // namespace mixg::detail
