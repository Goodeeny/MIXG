#include "plan/StripRun.h"

#include "core/Dsp.h"
#include "plan/BusFxRun.h"
#include "plan/KernelRegistry.h"

#include <cmath>
#include <cstring>

namespace mixg::detail {

namespace {

constexpr float kPi = 3.14159265f;

// Суммирование с рампом уровня посыла за блок (без щелчка).
inline void addRamped(float* dst, const float* src, PFrames n, float from, float to) noexcept {
    if (!dst) return;
    if (from == to) {
        if (to != 0.0f) mixWithGain(dst, src, n, to);
        return;
    }
    const float step = (to - from) / static_cast<float>(n);
    float g = from;
    for (PFrames i = 0; i < n; ++i) {
        g += step;
        dst[i] += src[i] * g;
    }
}

} // namespace

// Тап "после слота N" для спектра EQ.
//
// Цепочка уже отработала in-place в preL/preR, поэтому снимок берём здесь —
// это ровно выход слота N (все предыдущие слоты учтены, все последующие — нет).
// Копируем только при включённом тапе: без открытого в UI эквалайзера
// лишнего memcpy нет.
//
// Моно-сумма (L+R)/2 — как у RTA мастер-выхода, чтобы график был сопоставим.
inline void tapAfterSlot(StripNodeState& s, int slot, PFrames n) noexcept {
    if (!s.tapBuf || slot < 0 || s.tapSlot < 0) return;
    if (slot != s.tapSlot) return;
    const float* L = s.preL;
    const float* R = s.preR;
    for (PFrames i = 0; i < n; ++i) s.tapBuf[i] = 0.5f * (L[i] + R[i]);
}

// Цепочка с тапом: как detail::runChain(), но после слота s.tapSlot
// копирует выход в s.tapBuf. Копирование — только одного блока и только
// пока UI держит эквалайзер открытым (tapBuf != nullptr).
void runChainTapped(StripNodeState& s, PFrames n) noexcept {
    for (int k = 0; k < s.chainCount; ++k) {
        ChainNode& node = s.chain[k];
        if (!node.valid() || node.bypass.load(std::memory_order_relaxed)) {
            // Слот в bypass всё равно "последний пройденный" — тап после него
            // должен видеть неизменённый сигнал.
            tapAfterSlot(s, k, n);
            continue;
        }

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

        node.desc->process(node.state, s.preL, s.preR, n, sc);
        if (node.desc->meter) {
            const int mn = node.desc->n_meters;
            const int upTo = mn < ChainNode::kMaxMeters ? mn : ChainNode::kMaxMeters;
            for (int m = 0; m < upTo; ++m)
                node.meterOut[m].store(node.desc->meter(node.state, m),
                                       std::memory_order_relaxed);
            node.meterCount.store(static_cast<uint8_t>(upTo), std::memory_order_relaxed);
        }

        tapAfterSlot(s, k, n);
    }
    // Цепочка пуста, но тап назначен на неё (slot 0 при 0 слотах) —
    // отдаём вход как есть: UI ждёт живой спектр, а не тишину.
    if (s.chainCount == 0 && s.tapBuf && s.tapSlot >= 0) tapAfterSlot(s, 0, n);
}

void runStrip(StripNodeState& s,
              const float* input,
              const MixTargets& t,
              int frames) noexcept {
    if (!input || !s.preL || !s.preR || !s.postL || !s.postR) return;
    const PFrames n = static_cast<PFrames>(frames);

    // Вход → pre (с физ. задержкой входа). Стрип создаёт стерео из моно-входа
    // и применяет панораму сразу: иначе пре-посылы в AUX теряли панораму.
    // Фаза (инверсия полярности) действует на весь сигнал канала — до всего.
    const float pan     = s.pan.load(std::memory_order_relaxed);
    const float ang     = (pan + 1.0f) * 0.25f * kPi;
    const float pol     = s.phase.load(std::memory_order_relaxed) ? -1.0f : 1.0f;
    const float panL    = std::cos(ang) * pol;
    const float panR    = std::sin(ang) * pol;

    // inputDb — подтяжка входа (нормализация слабого источника).
    const float inputDb = s.inputDb.load(std::memory_order_relaxed);
    const float inGain  = (inputDb != 0.0f) ? dbToLin(inputDb) : 1.0f;
    const float gL = panL * inGain;
    const float gR = panR * inGain;

    if (s.inputDelay.L.delay > 0) {
        for (PFrames i = 0; i < n; ++i) { s.preL[i] = input[i] * gL; s.preR[i] = input[i] * gR; }
        s.inputDelay.process(s.preL, s.preR, n);
    } else {
        for (PFrames i = 0; i < n; ++i) { s.preL[i] = input[i] * gL; s.preR[i] = input[i] * gR; }
    }

    // Снимок параметров: одно чтение на блок.
    const float faderDb = s.faderDb.load(std::memory_order_relaxed);

    const float trimDb  = s.trimDb.load(std::memory_order_relaxed);
    const float mute    = (s.mute.load(std::memory_order_relaxed) || t.groupMuted) ? 0.0f : 1.0f;

    if (trimDb != 0.0f) {
        const float g = dbToLin(trimDb);
        for (PFrames i = 0; i < n; ++i) { s.preL[i] *= g; s.preR[i] *= g; }
    }

    runChainTapped(s, n);

    // PDC стрипа до ветвления: выравнивает эту ветку с остальными до того,
    // как она уйдёт в мастер и в посылы.
    if (s.pdc.L.delay > 0) s.pdc.process(s.preL, s.preR, n);

    // Ключ для чужих сайдчейнов — ПОСЛЕ PDC, чтобы источник и приёмник
    // жили в одной временной плоскости. Моно-сумма — как у детекторов.
    if (s.scKey) {
        for (PFrames i = 0; i < n; ++i) s.scKey[i] = (s.preL[i] + s.preR[i]) * 0.5f;
    }

    // Пре-фейдерные посылы — берут сигнал после chain, минуя фейдер и mute.
    for (int k = 0; k < s.sendCount; ++k) {
        if (!s.sendPre[k]) continue;
        const int b = s.sendBus[k];
        if (!t.destL[b]) continue;
        const float target = dbToLin(s.sendDb[k].load(std::memory_order_relaxed));
        addRamped(t.destL[b], s.preL, n, s.curSend[k], target);
        addRamped(t.destR[b], s.preR, n, s.curSend[k], target);
        s.curSend[k] = target;
    }

    // Fader + mute + solo. Панорама уже в pre, здесь только громкость.
    const float g = dbToLin(faderDb);
    const float tL = g;
    const float tR = g;

    // Соло другого канала приглушает этот стрип, но НЕ трогает его mainOn
    // и посылы — приглушение единообразно и плавно.
    const float muteTarget = mute * t.soloAttn;

    const float invN = 1.0f / static_cast<float>(n);
    const float dL = (tL - s.curGainL) * invN;
    const float dR = (tR - s.curGainR) * invN;
    const float dM = (muteTarget - s.curMute) * invN;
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
    s.curMute  = muteTarget;

    // Метр: пик пост-фейдерного сигнала. Ловим клип выше 1.0.
    {
        float peak = peakOf(s.postL, n);
        const float pr = peakOf(s.postR, n);
        if (pr > peak) peak = pr;
        s.meterPeak.store(peak, std::memory_order_relaxed);
        s.meterPeakDb.store(peak > 1e-6f ? 20.0f * std::log10(peak) : -60.0f,
                            std::memory_order_relaxed);
        if (peak > 1.0f) s.clip.store(1, std::memory_order_relaxed);
    }

    // Main — ровно в одну точку: мастер или вход группы.
    // mainOn выключен — стрип молчит в main (посылы в AUX/FX при этом живы).
    if (t.mainL && s.mainOn.load(std::memory_order_relaxed)) {
        mixNoGain(t.mainL, s.postL, n);
        mixNoGain(t.mainR, s.postR, n);
    }

    // Пост-фейдерные посылы.
    for (int k = 0; k < s.sendCount; ++k) {
        if (s.sendPre[k]) continue;
        const int b = s.sendBus[k];
        if (!t.destL[b]) continue;
        const float target = dbToLin(s.sendDb[k].load(std::memory_order_relaxed));
        addRamped(t.destL[b], s.postL, n, s.curSend[k], target);
        addRamped(t.destR[b], s.postR, n, s.curSend[k], target);
        s.curSend[k] = target;
    }
}

void freeStrip(StripNodeState& s) noexcept {
    delete[] s.preL;   s.preL = nullptr;
    delete[] s.preR;   s.preR = nullptr;
    delete[] s.postL;  s.postL = nullptr;
    delete[] s.postR;  s.postR = nullptr;
    delete[] s.scKey;  s.scKey = nullptr;
    delete[] s.tapBuf; s.tapBuf = nullptr;

    delete[] s.inputDelay.L.buf; s.inputDelay.L.buf = nullptr;
    delete[] s.inputDelay.R.buf; s.inputDelay.R.buf = nullptr;
    delete[] s.pdc.L.buf;        s.pdc.L.buf = nullptr;
    delete[] s.pdc.R.buf;        s.pdc.R.buf = nullptr;

    for (int k = 0; k < s.chainCount; ++k) {
        freeKernelState(s.chain[k].desc, s.chain[k].state);
        s.chain[k].state = nullptr;
        s.chain[k].desc  = nullptr;
    }
    s.chainCount = 0;
}

} // namespace mixg::detail
