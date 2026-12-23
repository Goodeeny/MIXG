// MIX.G — исполнение шин с собственной цепочкой эффектов: сабгруппы, AUX, FX.
//
// У всех трёх разная маршрутизация (сабгруппа → master или родительская шина,
// AUX → матрица выхода, FX → master как wet), но одинаковое тело:
// цепочка → фейдер/mute с ramp → метр → PDC → суммирование в назначение.
// Одинаковое тело вынесено сюда, чтобы правила обработки не разъезжались.
#pragma once

#include "plan/PlanNodes.h"

namespace mixg::detail {

// Результат суммирования шины: 0 = шину слышно, 1 = больше не нужна в ветке.
struct BusFxCore {
    float*   L         = nullptr;
    float*   R         = nullptr;
    std::atomic<float>*   faderDb  = nullptr;
    std::atomic<float>*   pan      = nullptr;   // −1..+1, баланс L/R
    std::atomic<uint8_t>* mute     = nullptr;
    std::atomic<int>*     muteGroup = nullptr;    // 0..7 (-1 = нет)
    std::atomic<uint32_t>* groupMask = nullptr;   // битмаска заглушённых групп
    std::atomic<float>*   meterPeak = nullptr;   // общий (max L,R) для одного метр
    std::atomic<float>*   meterPeakDb = nullptr;
    std::atomic<uint8_t>* clip     = nullptr;
    // L/R раздельно — для двойного индикатора шин.
    std::atomic<float>*   meterPeakL = nullptr;
    std::atomic<float>*   meterPeakR = nullptr;
    float*   meterSmoothL = nullptr;  // RT-only: PPM ballistics (дБ)
    float*   meterSmoothR = nullptr;
    float*   curGain   = nullptr;
    float*   curMute   = nullptr;
    float*   curPanL   = nullptr;   // баланс (центр = unity)
    float*   curPanR   = nullptr;
    StereoDelay* pdc   = nullptr;
};

// Обработать буфер шины. soloAttn — множитель от соло-логики (1.0 = нет).
// Затем записать результат в destL/destR (если указатели заданы).
void runBusCore(const BusFxCore& c, float* destL, float* destR,
                float soloAttn, int frames) noexcept;

// Освободить буферы и цепочку.
void freeBusFx(float*& L, float*& R, StereoDelay& pdc,
               ChainNode* chain, int& chainCount) noexcept;

// Прогнать цепочку вставок in-place.
//
// Ключ для детекторных ядер планировщик уже положил в node.scBuf
// (выровненный буфер источника, см. PlanNodes.h). Если scBuf == nullptr,
// ядро работает по собственному сигналу.
void runChain(ChainNode* chain, int count, float* L, float* R, PFrames n) noexcept;

// Один узел цепочки (для поузлового исполнения с съёмом состояния,
// напр. master-цепь с тапами «pre slot N» для матрицы AUX).
void runChainNode(ChainNode& node, float* L, float* R, PFrames n) noexcept;

// Цепочка в МОНО: один буфер. Ядра, умеющие processMono, вызываются
// один раз; прочие — process(buf, buf). Экономия ×2 на eq8.
void runChainMono(ChainNode* chain, int count, float* buf, PFrames n) noexcept;

} // namespace mixg::detail
