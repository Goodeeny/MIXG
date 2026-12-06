#include "plan/BusFxRun.h"

#include "core/Dsp.h"
#include "plan/KernelRegistry.h"

#include <algorithm>
#include <cmath>

namespace mixg::detail {

// Применить живые параметры нативного ядра (RT-поток). set+process на одном
// потоке — нет гонки с control. Вызывается на каждом блоке перед process.
static inline void applyLiveParams(ChainNode& node) noexcept {
    if (!node.liveVals || node.liveN <= 0 || !node.desc || !node.desc->set) return;
    float v[kMaxKernelParams];
    const int np = std::min(node.liveN, static_cast<int>(node.desc->n_params));
    for (int i = 0; i < np; ++i) v[i] = node.liveVals[i].load(std::memory_order_relaxed);
    node.desc->set(node.state, v, false);
}

void runChain(ChainNode* chain, int count, float* L, float* R, PFrames n) noexcept {
    for (int k = 0; k < count; ++k) {
        ChainNode& node = chain[k];
        if (!node.valid()) continue;
        applyLiveParams(node);
        if (node.bypass.load(std::memory_order_relaxed)) continue;

        // Сайдчейн: один снимок атомиков на блок. Ключ уже выровнен по PDC
        // и лежит в node.scBuf (планировщик заполняет его до вызова).
        const float* key = node.scBuf;
        if (!key || !node.scEnabled.load(std::memory_order_relaxed)) key = nullptr;

        ScParams sc{};
        if (key) {
            sc.buffer  = key;
            sc.frames  = n;
            sc.active  = true;
            sc.keyMode = node.scKeyMode.load(std::memory_order_relaxed);
            sc.keyFreq = node.scKeyFreq.load(std::memory_order_relaxed);
            sc.keyQ    = node.scKeyQ.load(std::memory_order_relaxed);
        }

        node.desc->process(node.state, L, R, n, sc);
        // Метры ядра → атомики узла (для живых графиков EQ/Gate).
        if (node.desc->meter) {
            const int mn = node.desc->n_meters;
            const int upTo = mn < ChainNode::kMaxMeters ? mn : ChainNode::kMaxMeters;
            for (int m = 0; m < upTo; ++m)
                node.meterOut[m].store(node.desc->meter(node.state, m),
                                       std::memory_order_relaxed);
            node.meterCount.store(static_cast<uint8_t>(upTo), std::memory_order_relaxed);
        }
    }
}

void runChainMono(ChainNode* chain, int count, float* buf, PFrames n) noexcept {
    for (int k = 0; k < count; ++k) {
        ChainNode& node = chain[k];
        if (!node.valid()) continue;
        applyLiveParams(node);
        if (node.bypass.load(std::memory_order_relaxed)) continue;

        const float* key = node.scBuf;
        if (!key || !node.scEnabled.load(std::memory_order_relaxed)) key = nullptr;

        ScParams sc{};
        if (key) {
            sc.buffer  = key;
            sc.frames  = n;
            sc.active  = true;
            sc.keyMode = node.scKeyMode.load(std::memory_order_relaxed);
            sc.keyFreq = node.scKeyFreq.load(std::memory_order_relaxed);
            sc.keyQ    = node.scKeyQ.load(std::memory_order_relaxed);
        }

        if (node.desc->processMono) {
            node.desc->processMono(node.state, buf, n, sc);
        } else {
            node.desc->process(node.state, buf, buf, n, sc);
        }
        if (node.desc->meter) {
            const int mn = node.desc->n_meters;
            const int upTo = mn < ChainNode::kMaxMeters ? mn : ChainNode::kMaxMeters;
            for (int m = 0; m < upTo; ++m)
                node.meterOut[m].store(node.desc->meter(node.state, m),
                                       std::memory_order_relaxed);
            node.meterCount.store(static_cast<uint8_t>(upTo), std::memory_order_relaxed);
        }
    }
}

void runBusCore(const BusFxCore& c, float* destL, float* destR,
                float soloAttn, int frames) noexcept {
    if (!c.L || !c.R) return;
    const PFrames n = static_cast<PFrames>(frames);

    // Фейдер + mute + соло: снимок параметров раз в блок, ramp по сэмплам.
    const float target = dbToLin(c.faderDb->load(std::memory_order_relaxed));
    bool muted = c.mute->load(std::memory_order_relaxed) != 0;
    if (!muted && c.muteGroup && c.groupMask) {
        const int g = c.muteGroup->load(std::memory_order_relaxed);
        if (g >= 0 && g < 32) {
            const uint32_t m = c.groupMask->load(std::memory_order_relaxed);
            if (m & (1u << g)) muted = true;
        }
    }
    const float mute   = (muted ? 0.0f : 1.0f) * soloAttn;
    // Баланс: центр = unity с обеих сторон, влево/вправо — глушим
    // противоположный канал. Сглажен, как и громкость.
    const float pan  = c.pan ? c.pan->load(std::memory_order_relaxed) : 0.0f;
    const float plT  = pan > 0.0f ? 1.0f - pan : 1.0f;
    const float prT  = pan < 0.0f ? 1.0f + pan : 1.0f;

    const float invN = 1.0f / static_cast<float>(n);
    const float d  = (target - *c.curGain) * invN;
    const float dm = (mute   - *c.curMute) * invN;
    const float dpL = c.curPanL ? (plT - *c.curPanL) * invN : 0.0f;
    const float dpR = c.curPanR ? (prT - *c.curPanR) * invN : 0.0f;
    float g  = *c.curGain;
    float gm = *c.curMute;
    float pl = c.curPanL ? *c.curPanL : 1.0f;
    float pr = c.curPanR ? *c.curPanR : 1.0f;
    for (PFrames i = 0; i < n; ++i) {
        g  += d;
        gm += dm;
        pl += dpL;
        pr += dpR;
        const float k = g * gm;
        c.L[i] *= k * pl;
        c.R[i] *= k * pr;
    }
    *c.curGain = target;
    *c.curMute = mute;
    if (c.curPanL) *c.curPanL = plT;
    if (c.curPanR) *c.curPanR = prT;

    // Метр — пик после фейдера/панорамы. L и R раздельно + общий + клип.
    // Ballistics (Ardour meter.cc): атака мгновенная, спад ~20 дБ/с.
    {
        const float fall = 20.0f * static_cast<float>(n) / 48000.0f;
        const float peakL = peakOf(c.L, n);
        const float peakR = peakOf(c.R, n);
        const float dbL = peakL > 1e-6f ? 20.0f * std::log10(peakL) : -120.0f;
        const float dbR = peakR > 1e-6f ? 20.0f * std::log10(peakR) : -120.0f;
        if (c.meterSmoothL) {
            float s = *c.meterSmoothL;
            s = (dbL > s) ? dbL : std::max(-120.0f, s - fall);
            *c.meterSmoothL = s;
            if (c.meterPeakL) c.meterPeakL->store(s, std::memory_order_relaxed);
        }
        if (c.meterSmoothR) {
            float s = *c.meterSmoothR;
            s = (dbR > s) ? dbR : std::max(-120.0f, s - fall);
            *c.meterSmoothR = s;
            if (c.meterPeakR) c.meterPeakR->store(s, std::memory_order_relaxed);
        }
        const float peak = peakL > peakR ? peakL : peakR;
        const float db = peak > 1e-6f ? 20.0f * std::log10(peak) : -120.0f;
        const float sAvg = (c.meterSmoothL && c.meterSmoothR)
                               ? std::max(*c.meterSmoothL, *c.meterSmoothR) : db;
        c.meterPeak->store(peak, std::memory_order_relaxed);
        c.meterPeakDb->store(sAvg, std::memory_order_relaxed);
        if (peak > 1.0f) c.clip->store(1, std::memory_order_relaxed);
    }

    if (c.pdc->L.delay > 0) c.pdc->process(c.L, c.R, n);

    if (destL && destR) {
        mixNoGain(destL, c.L, n);
        mixNoGain(destR, c.R, n);
    }
}

void freeBusFx(float*& L, float*& R, StereoDelay& pdc,
               ChainNode* chain, int& chainCount) noexcept {
    delete[] L; L = nullptr;
    delete[] R; R = nullptr;
    delete[] pdc.L.buf; pdc.L.buf = nullptr;
    delete[] pdc.R.buf; pdc.R.buf = nullptr;

    for (int k = 0; k < chainCount; ++k) {
        freeKernelState(chain[k].desc, chain[k].state);
        chain[k].state = nullptr;
        chain[k].desc  = nullptr;
    }
    chainCount = 0;
}

} // namespace mixg::detail
