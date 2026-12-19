// MIX.G — состояния узлов плана. Чистые данные; память выделяет Plan.
//
// Параметры, которые можно менять БЕЗ пересборки плана, хранятся здесь как
// std::atomic<float>: control-поток пишет, RT читает один раз на блок.
// Это fast-path для фейдеров, панорамы и кнопок.
#pragma once

#include "core/Dsp.h"
#include "core/Types.h"
#include "dsp/Kernel.h"
#include "plan/ModelParts.h"
#include "plan/PlanMatrix.h"

#include <atomic>

namespace mixg {

// Один узел цепочки вставок (native-ядро; позже — plugin-адаптер).
struct ChainNode {
    const KernelDesc* desc   = nullptr;
    void*             state  = nullptr;

    std::atomic<bool> bypass{false};
    std::atomic<uint8_t> pendingParamMask; // (зарезервировано под ramp-очереди)

    // Указатель на модели параметров слота (живые). RT читает значения в начале
    // блока и вызывает desc->set сам — на RT-потоке, вместе с process.
    // ВАЖНО: это массив Param (value+stamp), шаг = sizeof(Param); читаем
    // liveParams[i].value, НЕ как float подряд (была бы грязь из stamp).
    const Param*              liveParams = nullptr;
    int                       liveN    = 0;
    // RT-кэш последних штампов: set() вызывается только при реальном
    // изменении параметра. Без этого desc->set() (а внутри LSP —
    // update_settings/перестройка коэффициентов) вызывался КАЖДЫЙ блок,
    // что у Gate приводило к зависанию в Gate::process.
    uint32_t                  liveStamp[kMaxKernelParams] = {0};
    bool                      liveDirty = true;   // первый блок — применить

    int latencySamples = 0;

    // Метры ядра последнего блока (порядок — MeterDesc дескриптора).
    // RT пишет после process(); control/API читает для живых графиков
    // (GR динамической полосы EQ, огибающая/GR/open гейта).
    static constexpr int kMaxMeters = 4;
    std::atomic<float>   meterOut[kMaxMeters];
    std::atomic<uint8_t> meterCount{0};

    // --- Сайдчейн ---
    // scSource — индекс источника ключа В ДОМЕНЕ приёмника (канал или
    // сабгруппа), −1 = нет. Нормализуется компилятором плана.
    //
    // Данные источника читаются через указатель scBuf, который планировщик
    // ставит в layoutRouting: buf живёт в узле-источнике (scKey).
    int scSource = -1;
    float* scBuf = nullptr;      // буфер ключа источника; nullptr = по своему сигналу
    std::atomic<uint8_t> scEnabled{0};
    std::atomic<uint8_t> scKeyMode{kKeyFilterOff};
    std::atomic<float>   scKeyFreq{1000.0f};
    std::atomic<float>   scKeyQ{0.7f};
    std::atomic<float>   scGain{1.0f};

    bool valid() const noexcept { return desc && state; }
};

// Применить живые параметры нативного ядра (RT-поток). set+process на одном
// потоке — нет гонки с control. Вызывается на каждом блоке перед process
// во ВСЕХ путях обработки цепочки (стрип, шина, aux, fx).
inline void applyNodeLiveParams(ChainNode& node) noexcept {
    if (!node.liveParams || node.liveN <= 0 || !node.desc || !node.desc->set) return;
    const int np = node.liveN < static_cast<int>(node.desc->n_params)
                       ? node.liveN : static_cast<int>(node.desc->n_params);
    // Быстрая проверка: изменился ли хоть один штамп.
    bool changed = node.liveDirty;
    for (int i = 0; i < np; ++i) {
        const uint32_t s = node.liveParams[i].stamp.load(std::memory_order_relaxed);
        if (s != node.liveStamp[i]) { changed = true; }
    }
    if (!changed) return;
    float v[kMaxKernelParams];
    for (int i = 0; i < np; ++i) {
        v[i] = node.liveParams[i].value.load(std::memory_order_relaxed);
        node.liveStamp[i] = node.liveParams[i].stamp.load(std::memory_order_relaxed);
    }
    node.liveDirty = false;
    node.desc->set(node.state, v, false);
}

// Сайдчейн-параметры узла (RT): внешний ключ / SELF / OFF.
//   scEnabled=false              → OFF: sc.keyOff=true, active=false
//   scEnabled=true, scBuf!=null  → внешний ключ (active=true, буфер источника)
//   scEnabled=true, scBuf==null  → SELF (детектор по своему сигналу: active=false, keyOff=false)
inline void fillScParams(const ChainNode& node, PFrames n, ScParams& sc) noexcept {
    sc = ScParams{};
    const bool on = node.scEnabled.load(std::memory_order_relaxed) != 0;
    const float* key = on ? node.scBuf : nullptr;
    if (key) {
        sc.buffer  = key;
        sc.frames  = n;
        sc.active  = true;
        sc.keyMode = node.scKeyMode.load(std::memory_order_relaxed);
        sc.keyFreq = node.scKeyFreq.load(std::memory_order_relaxed);
        sc.keyQ    = node.scKeyQ.load(std::memory_order_relaxed);
        sc.keyGain = dbToLin(node.scGain.load(std::memory_order_relaxed));
    } else if (!on) {
        sc.keyOff = true;
    }
}

// --- Стерео-кольцо задержки (PDC и физ. задержки) ---
struct StereoDelay {
    DelayLine L;
    DelayLine R;

    void clear() noexcept { L.clear(); R.clear(); }

    void process(float* l, float* r, PFrames n) noexcept {
        L.process(l, l, n);
        R.process(r, r, n);
    }
};

// Стрип (входной канал). Изменяемые параметры — атомарные.
struct StripNodeState {
    int  stripId   = -1;
    int  physInput = -1;
    int  inputDelaySamples = 0;   // физическое выравнивание входа (на момент компиляции)
    int  ownLatency = 0;           // сумма latency ядер цепочки, сэмплы

    // Маршрутизация (структурная):
    //   mainIn  — куда идёт main (после fader/pan): -1 = мастер, b = шина b
    //   pre[п]  — пре-фейдерные посылы в шины (атомики, fast-path)
    //   post[п] — пост-фейдерные посылы
    int     mainIn    = -1;
    uint8_t sendCount = 0;
    uint8_t sendBus[kMaxSends]{};
    uint8_t sendPre[kMaxSends]{};

    std::atomic<float>   faderDb{0.0f};
    std::atomic<float>   trimDb{0.0f};
    std::atomic<float>   inputDb{0.0f};      // подтяжка входа (до цепочки)
    std::atomic<float>   pan{0.0f};
    std::atomic<uint8_t> mute{0};
    std::atomic<int>     muteGroup{-1};     // 0..7 (-1 = без группы)
    std::atomic<uint8_t> solo{0};
    std::atomic<uint8_t> phase{0};          // инверсия полярности (fast-path)
    std::atomic<uint8_t> mainOn{1};         // main в destination
    std::atomic<float>   sendDb[kMaxSends]{};
    // Панорама ПОСЫЛА (действует только в стерео-назначение).
    std::atomic<float>   sendPan[kMaxSends]{};

    // Метр: пик блока после фейдера и пана (как в референсе — столбик).
    // fast-path чтения из UI; обновляется RT один раз на блок.
    std::atomic<float>   meterPeak{0.0f};     // 0..1 линейный (мгновенный clip-пик)
    std::atomic<float>   meterPeakDb{-60.0f}; // для UI
    // Стерео-канал: раздельные L/R (для двух-метрового индикатора).
    std::atomic<float>   meterPeakL{-60.0f};
    std::atomic<float>   meterPeakR{-60.0f};
    std::atomic<uint8_t> clip{0};             // 1 = перегруз, сбрасывается UI
    float                meterSmooth = 0.0f;  // RT-only: PPM ballistics (атака/спад)
    float                meterSmoothL = -120.0f;  // RT-only L
    float                meterSmoothR = -120.0f;  // RT-only R

    StereoDelay inputDelay;
    StereoDelay pdc;

    // --- Тип канала (fast-path, без пересборки) ---
    //
    // МОНО (default): источник — один физ. канал; цепочка одним буфером
    // (processMono), после фейдера — postMono БЕЗ панорамы. Панорама
    // применяется при отправке (мастер — pan канала, стерео-AUX — pan посыла,
    // моно-AUX — не применяется вовсе).
    //
    // СТЕРЕО: источник — пара физ. каналов, цепочка в L/R, postL/postR.
    std::atomic<uint8_t> stereo{0};
    int physInputR = -1;

    // Моно-путь
    float* mono     = nullptr;  // рабочий буфер цепочки
    float* postMono = nullptr;  // после фейдера, БЕЗ панорамы

    float* preL  = nullptr;   // стерео: вход стрипа после chain (до fader)
    float* preR  = nullptr;
    float* postL = nullptr;   // стерео: после fader, в main и пост-посылы
    float* postR = nullptr;

    float curGainL = 1.0f;    // сглаживание фейдера между блоками
    float curGainR = 1.0f;
    float curMute  = 1.0f;
    float curMainPanL = 0.70710678f; // сглаживание панорамы канала→main (равномощн.)
    float curMainPanR = 0.70710678f; // центр моно: cos/sin 45° (pan=0)
    float curSend[kMaxSends]{};   // сглаживание уровней посылов
    float curSendPanL[kMaxSends]{}; // сглаживание pan посыла (L) в стерео-назначение
    float curSendPanR[kMaxSends]{}; // сглаживание pan посыла (R)
    bool  curSendPanInit = false;   // первая инициализация (без рампа)

    // Буфер ключа для чужих сайдчейнов (моно, блок кадров). Заполняется
    // после PDC — сигнал уже выровнен по фазе со всеми ветками.
    float* scKey = nullptr;

    // --- Тап для спектра слота (RTA эквалайзера) ---
    // tapBuf — моно-сигнал ПОСЛЕ слота tapSlot (все предыдущие учтены).
    // Включение/выключение — атомарно, без пересборки плана: UI открыл
    // эквалайзер → выставил tapSlot и получил буфер из контрольной плана.
    float* tapBuf  = nullptr;   // nullptr = тап выключен, RT не копирует
    std::atomic<int> tapSlot{-1};  // индекс слота после которого снимается спектр (RT читает)

    int       chainCount = 0;
    ChainNode chain[kMaxSlots];
};

// Шина (группа).
//
// Модель «дочерняя шина»: main шины уходит либо в мастер (outTarget = -1),
// либо в другую шину (outTarget = b). Если шина-родитель назначена, её ветка
// короче на latency оставшихся шагов, и PDC дополняет её — так иерархия
// групп не даёт фазовых расхождений.
struct BusNodeState {
    int busId = -1;
    int outTarget = -1;           // -1 = мастер, иначе индекс шины (без петель)

    // Посылы сабгруппы в AUX (структурные; правило маршрутизации — только AUX).
    uint8_t sendCount = 0;
    uint8_t sendBus[kMaxSends]{};
    uint8_t sendPre[kMaxSends]{};
    std::atomic<float>   sendDb[kMaxSends]{};
    std::atomic<float>   sendPan[kMaxSends]{};

    std::atomic<float>   faderDb{0.0f};
    std::atomic<float>   pan{0.0f};        // −1..+1: шины всегда стерео
    std::atomic<uint8_t> mute{0};
    std::atomic<int>     muteGroup{-1};   // 0..7 (-1 = без группы)
    std::atomic<uint8_t> solo{0};
    std::atomic<uint8_t> mainOn{1};

    // Метр (см. StripNodeState)
    std::atomic<float>   meterPeak{0.0f};
    std::atomic<float>   meterPeakDb{-60.0f};
    std::atomic<float>   meterPeakL{-60.0f};
    std::atomic<float>   meterPeakR{-60.0f};
    std::atomic<uint8_t> clip{0};
    float                meterSmoothL = -120.0f;  // RT-only PPM ballistics
    float                meterSmoothR = -120.0f;

    int     ownLatency  = 0;      // сумма latency ядер цепочки шины

    StereoDelay pdc;

    float* busL = nullptr;        // вход шины (сумма посылов)
    float* busR = nullptr;

    // Буфер ключа для чужих сайдчейнов (моно, блок кадров).
    float* scKey = nullptr;

    // Тап для спектра слота (как у StripNodeState).
    float* tapBuf  = nullptr;
    std::atomic<int> tapSlot{-1};

    float curGain = 1.0f;
    float curMute = 1.0f;
    float curPanL = 1.0f;
    float curPanR = 1.0f;

    // Сглаживание посылов (как у StripNodeState).
    float curSend[kMaxSends]{};
    float curSendPanL[kMaxSends]{};
    float curSendPanR[kMaxSends]{};
    bool  curSendPanInit = false;

    int       chainCount = 0;
    ChainNode chain[kMaxSlots];
};

// Логический выход → физический канал.
// enable[i] — источник i (см. PlanMatrix.h): master L/R, сабгруппы, AUX.
// Массив плоский: матрица моно, поэтому вход в один канал — обычный случай,
// а сочетание нескольких источников суммируется без особого кода.
struct OutputNodeState {
    int   physOut       = -1;

    std::atomic<uint8_t> enable[kMaxOutSrc]{};

    std::atomic<int> delaySamples{0};

    DelayLine pdc;
};

// AUX-шина (монитор): собственная сумма + цепочка эффектов + фейдер.
// В мастер НИКОГДА не возвращается — только на физический выход через
// матрицу OutputNodeState::enableAux.
// postMaster=1 — «режим матрицы»: AUX питается сигналом мастера (post-master)
// и обрабатывается ПОСЛЕ мастера (Plan::run).
struct AuxNodeState {
    int auxId = -1;

    std::atomic<float>   faderDb{0.0f};
    std::atomic<uint8_t> mute{0};
    std::atomic<int>     muteGroup{-1};   // 0..7 (-1 = без группы)
    std::atomic<uint8_t> postMaster{0};

    std::atomic<float>   meterPeak{0.0f};
    std::atomic<float>   meterPeakDb{-60.0f};
    std::atomic<float>   meterPeakL{-60.0f};
    std::atomic<float>   meterPeakR{-60.0f};
    std::atomic<uint8_t> clip{0};
    float                meterSmoothL = -120.0f;
    float                meterSmoothR = -120.0f;

    int ownLatency = 0;

    StereoDelay pdc;

    // Моно (default): используется только auxL, auxR = nullptr.
    // Стерео: оба буфера, панорама посылов раскладывает L/R.
    std::atomic<uint8_t> stereo{0};
    float* auxL = nullptr;
    float* auxR = nullptr;

    // Тап спектра после слота (RTA-эквалайзеры). Как у Strip/Bus.
    float* tapBuf = nullptr;
    std::atomic<int> tapSlot{-1};

    float curGain = 1.0f;
    float curMute = 1.0f;

    // Панорама шины. Применяется после цепочки, до фейдера/мастера.
    // Сглажено, как и громкость: панорама без сглаживания щёлкает.
    std::atomic<float>   pan{0.0f};
    float curPanL = 1.0f;
    float curPanR = 1.0f;

    int       chainCount = 0;
    ChainNode chain[kMaxSlots];
};

// FX-канал: принимает посылы, прогоняет цепочку и отдаёт результат в master.
// dryDb позволяет продублировать прямой сигнал (обычно выключен).
struct FxNodeState {
    int fxId = -1;

    // Посылы FX в AUX (структурные; правило маршрутизации — только AUX).
    uint8_t sendCount = 0;
    uint8_t sendBus[kMaxSends]{};
    uint8_t sendPre[kMaxSends]{};
    std::atomic<float>   sendDb[kMaxSends]{};
    std::atomic<float>   sendPan[kMaxSends]{};

    std::atomic<float>   faderDb{0.0f};
    std::atomic<float>   dryDb{-200.0f};
    std::atomic<uint8_t> mute{0};
    std::atomic<uint8_t> solo{0};
    std::atomic<int>     muteGroup{-1};   // 0..7 (-1 = без группы)
    std::atomic<uint8_t> toMaster{1};

    std::atomic<float>   meterPeak{0.0f};
    std::atomic<float>   meterPeakDb{-60.0f};
    std::atomic<float>   meterPeakL{-60.0f};
    std::atomic<float>   meterPeakR{-60.0f};
    std::atomic<uint8_t> clip{0};
    float                meterSmoothL = -120.0f;
    float                meterSmoothR = -120.0f;

    int ownLatency = 0;

    StereoDelay pdc;

    float* fxL = nullptr;
    float* fxR = nullptr;

    // Тап спектра после слота (RTA-эквалайзеры). Как у Strip/Bus.
    float* tapBuf = nullptr;
    std::atomic<int> tapSlot{-1};

    float curGain = 1.0f;
    float curMute = 1.0f;
    float curDry  = 0.0f;

    std::atomic<float>   pan{0.0f};
    float curPanL = 1.0f;
    float curPanR = 1.0f;

    // Сглаживание посылов (как у StripNodeState).
    float curSend[kMaxSends]{};
    float curSendPanL[kMaxSends]{};
    float curSendPanR[kMaxSends]{};
    bool  curSendPanInit = false;

    int       chainCount = 0;
    ChainNode chain[kMaxSlots];
};

// Мастер-секция.
struct MasterNodeState {
    std::atomic<float>   gainDb{0.0f};
    std::atomic<float>   limiterThresh{0.0f};
    std::atomic<float>   pan{0.0f};        // −1..+1: баланс L/R мастера
    std::atomic<uint8_t> emergencyMute{0};

    // Соло-логика: сколько соло активно и уровень приглушения остальных.
    // Счётчик вместо bool: два солированных стрипа не должны отменять друг друга.
    std::atomic<int>   soloCount{0};
    std::atomic<float> soloMuteDb{-20.0f};   // приглушение не-соло (Ardour: -20)
    // Битмаска мьют-групп (0..7): старший бит группы включён = группа
    // заглушена. Один mute любого участника глушит всю группу.
    std::atomic<uint32_t> muteGroupMask{0};

    float curGain = 1.0f;
    float curLim  = 1.0f;
    float curSoloMute = 1.0f;   // ramp уровня приглушения
    float curPanL = 1.0f;       // баланс (центр = unity)
    float curPanR = 1.0f;

    // Метр мастера: L и R раздельно + клип.
    std::atomic<float> masterPeak{0.0f};
    std::atomic<float> masterPeakDb{-60.0f};
    std::atomic<float> masterPeakL{-60.0f};
    std::atomic<float> masterPeakR{-60.0f};
    std::atomic<uint8_t> masterClip{0};
    // Ballistics (PPM 20 дБ/с).
    float masterSmoothL = -120.0f;
    float masterSmoothR = -120.0f;
    // True-peak: оценка inter-sample по 4× передискретизации (дБTP).
    std::atomic<float> masterTruePeakDb{-120.0f};
    std::atomic<uint8_t> masterTpClip{0};
    float tpStateL[8]{};   // история для полифазного FIR (L)
    float tpStateR[8]{};   // (R)
    float masterTpSmooth = -120.0f;
    // K-meter (K-20): RMS-подобный с интеграцией + гейт; шкала −60..+20.
    std::atomic<float> masterKmeterDb{-60.0f};
    float kSmoothPow = 0.0f;   // интегральное среднее мощности
    // LUFS (BS.1770): K-weighting + momentary(400мс)/short(3с)/integrated.
    KWeight lufsK[2];          // L,R
    std::atomic<float> lufsMomentary{-70.0f};
    std::atomic<float> lufsShort{-70.0f};
    std::atomic<float> lufsIntegrated{-70.0f};
    double lufsBlkSq = 0.0;    // накопитель мощности текущего блока(100мс)
    int    lufsBlkCnt = 0;     // сэмплов в блоке
    float  lufsRing[30]{};     // кольцо мощностей блоков (для short; момент=4)
    int    lufsRingPos = 0;
    double lufsIntSum = 0.0;   // накопление для integrated (с absolute gate)
    long   lufsIntCnt = 0;

    // Цепочка вставок мастера (до гейна/панорамы).
    int       chainCount = 0;
    ChainNode chain[kMaxSlots];
};

// Моно-мастер (Main M/C, как в X32): отдельная шина из суммы L/R
// стерео-мастера (post). Имеет СВОЮ цепочку слотов и свой фейдер.
// mode: 0 = выкл, 1 = sum (L+R)/2, 2 = diff (L−R)/2.
struct MonoMasterNodeState {
    std::atomic<int>   mode{0};
    std::atomic<float> gainDb{0.0f};
    std::atomic<uint8_t> mute{0};

    float* mono = nullptr;      // моно-буфер (результат)
    std::atomic<float> meterPeakDb{-60.0f};
    float meterSmooth = -120.0f;
    float curGain = 1.0f;
    float curMute = 1.0f;

    int       chainCount = 0;
    ChainNode chain[kMaxSlots];
};

} // namespace mixg
