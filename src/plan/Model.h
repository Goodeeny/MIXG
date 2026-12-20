// MIX.G — декларативная модель сессии (control-сторона).
// Только данные: компилятор плана читает модель и строит Plan.
// RT-поток эту модель НЕ видит — он видит только опубликованный Plan.
//
// Все массивы моделей — ModelArray: он гарантированно конструирует элементы.
// std::array здесь неприменим: у агрегатов с std::atomic нет неявного
// конструктора по умолчанию, и std::array их не инициализирует.
#pragma once

#include "core/Types.h"
#include "plan/ModelArray.h"
#include "plan/ModelParts.h"
#include "plan/PlanMatrix.h"

#include <atomic>
#include <cstdint>
#include <string>

namespace mixg {

struct StripModel {
    StripModel() {
        // Посыл по умолчанию выключен, иначе strip отправляет во все шины.
        for (int b = 0; b < kMaxSends; ++b) sends[b].value.store(kSendOffDb);
        // Ширина стереобазы по умолчанию 100% (не сворачивать в моно!).
        width.value.store(100.0f);
    }

    std::string name;

    Param faderDb;       // -60..+10
    Param pan;           // -1..+1 — панорама КАНАЛА (для мастера)
    // Ширина стереобазы (стерео-канал): 0 — моно (L+R в центр), 100 — штатная
    // ширина. >100 — расширение (M/S: Mid + k*Side). Действует на стерео-каналы
    // (у моно нечего расширять).
    Param width;         // 0..200, %
    Param inputDb;       // подтяжка входа
    Param inputDelayMs;  // задержка выравнивания (физ.)
    Param trimDb;        // до chain

    std::atomic<uint8_t> mute{0};
    std::atomic<uint8_t> solo{0};
    std::atomic<uint8_t> phase{0};
    std::atomic<uint8_t> active{0};

    // Стерео-канал: источника два (physInput, physInput+1).
    std::atomic<uint8_t> stereo{0};

    std::atomic<int>     physInput{-1};   // индекс в карте входов устройства (L для стерео)
    // Правый вход стерео-канала. -1 = авто (physInput+1); ≥0 — задан явно
    // (роутинг L и R отдельно, как в матрице IN).
    std::atomic<int>     physInputR{-1};
    std::atomic<int>     groupAssign{-1}; // шина-родитель main (-1 = прямой мастер)
    std::atomic<int>     muteGroup{-1};   // мьют-группа 0..7 (-1 = без группы)
    std::atomic<uint8_t> mainSend{1};     // main включён (иначе канал молчит в master)

    // Посылы. Индекс b — единое пространство назначений (Types.h):
    //   0..kAuxBase-1    — сабгруппы
    //   kAuxBase..kFxBase-1 — AUX (мониторы)
    //   kFxBase..kFxLimit-1 — FX
    ModelArray<Param, kMaxSends>    sends;      // уровень посыла в шину b
    // Панорама ПОСЫЛА. Действует ТОЛЬКО в стерео-назначение (стерео-AUX);
    // в моно - игнорируется. Не зависит от pan канала: один и тот же бас
    // может быть по центру в мастере и слева в мониторе барабанщика.
    ModelArray<Param, kMaxSends>    sendPan;
    std::atomic<uint8_t> sendPre[kMaxSends]{};

    ModelArray<SlotModel, kMaxSlots> slots;
    std::atomic<uint8_t> slotCount{0};
};

struct BusModel {
    BusModel() {
        for (int b = 0; b < kMaxSends; ++b) sends[b].value.store(kSendOffDb);
    }
    std::string name;
    Param faderDb;
    Param pan;                          // −1..+1: шины всегда стерео
    std::atomic<uint8_t> mute{0};
    std::atomic<int>     muteGroup{-1};   // мьют-группа 0..7
    std::atomic<uint8_t> solo{0};
    std::atomic<uint8_t> active{0};
    std::atomic<uint8_t> outTarget{0};   // 0 = мастер, b+1 = другая сабгруппа
    std::atomic<uint8_t> addToMaster{1};
    ModelArray<SlotModel, kMaxSlots> slots;
    std::atomic<uint8_t> slotCount{0};
    ModelArray<Param, kMaxBuses>     interSends;
    // Посылы сабгруппы: ТОЛЬКО в AUX (правило маршрутизации).
    // Индекс — единое пространство назначений (Types.h): kAuxBase + a.
    ModelArray<Param, kMaxSends>     sends;
    ModelArray<Param, kMaxSends>     sendPan;
    std::atomic<uint8_t> sendPre[kMaxSends]{};
};

// AUX-шина — мониторная: отдельная сущность, НЕ входит в master автоматически.
// Задача: отправить туда пре-фейдерный сигнал с каналов и восстановить его
// на физическом выходе (OutputModel). Своя цепочка эффектов (8 слотов).
// Принимает посылы от каналов, сабгрупп и FX. Сама никуда не посылает.
struct AuxModel {
    std::string name;
    Param faderDb;
    Param pan;                          // -1..+1, как у каналов
    // Моно/стерео монитор. Моно (default) — один буфер, pan посылов не
    // применяется. Стерео — два буфера, панорама ПОСЫЛА раскладывает L/R.
    std::atomic<uint8_t> stereo{0};
    std::atomic<uint8_t> mute{0};
    std::atomic<int>     muteGroup{-1};   // мьют-группа 0..7 (-1 = без группы)
    std::atomic<uint8_t> active{0};
    // «Режим матрицы»: AUX питается сигналом мастера (post-master)
    // и обрабатывается после него. На физический выход — как обычный AUX.
    std::atomic<uint8_t> postMaster{0};
    ModelArray<SlotModel, kMaxSlots> slots;
    std::atomic<uint8_t> slotCount{0};
};

// FX-канал (`решение А`): принимает посылы, обрабатывает цепочкой и
// возвращает результат в master с собственным фейдером (wet в main).
// Может посылать ТОЛЬКО в AUX (правило маршрутизации).
struct FxModel {
    FxModel() {
        for (int b = 0; b < kMaxSends; ++b) sends[b].value.store(kSendOffDb);
    }
    std::string name;
    Param faderDb{std::atomic<float>(0.0f)};
    Param pan{std::atomic<float>(0.0f)}; // -1..+1
    Param dryDb{std::atomic<float>(-200.0f)};   // прямой сигнал (по умолчанию выкл.)
    std::atomic<uint8_t> mute{0};
    std::atomic<uint8_t> solo{0};
    std::atomic<int>     muteGroup{-1};   // мьют-группа 0..7 (-1 = без группы)
    std::atomic<uint8_t> active{0};
    std::atomic<uint8_t> toMaster{1};
    ModelArray<SlotModel, kMaxSlots> slots;
    std::atomic<uint8_t> slotCount{0};
    // Посылы FX: ТОЛЬКО в AUX. Индекс — kAuxBase + a.
    ModelArray<Param, kMaxSends>     sends;
    ModelArray<Param, kMaxSends>     sendPan;
    std::atomic<uint8_t> sendPre[kMaxSends]{};
};

struct OutputModel {
    // Источники: outSrcMasterL/R, outSrcBus(b), outSrcAux(a) — см. PlanMatrix.h.
    std::atomic<uint8_t> enabled[kMaxOutSrc]{};
    Param delayMs;                        // фиксированная задержка выхода
    std::atomic<int>     physOutput{-1};  // индекс физического выхода
    std::atomic<uint8_t> active{0};
};

struct MasterModel {
    Param gainDb;
    Param pan;             // −1..+1: мастер всегда стерео
    Param limiterThresh;   // dB, 0 = без лимитера
    std::atomic<uint8_t> emergencyMute{0};
    std::atomic<float>   soloAttnDb{-12.0f};
    // Цепочка вставок мастера (как у канала): до гейна/панорамы.
    ModelArray<SlotModel, kMaxSlots> slots;
    std::atomic<uint8_t> slotCount{0};
};

// Моно-мастер (Main M/C, как в X32): сумма/разность L/R стерео-мастера.
// mode: 0 = выкл, 1 = sum (L+R)/2, 2 = diff (L−R)/2. Своя цепочка + фейдер.
struct MonoMasterModel {
    std::atomic<int>   mode{0};
    Param gainDb;
    std::atomic<uint8_t> mute{0};
    ModelArray<SlotModel, kMaxSlots> slots;
    std::atomic<uint8_t> slotCount{0};
};

struct EngineModel {
    int sampleRate = 48000;
    int period     = 64;

    std::atomic<int> stripCount{0};
    std::atomic<int> busCount{0};
    std::atomic<int> auxCount{0};
    std::atomic<int> fxCount{0};
    std::atomic<int> outCount{0};
    // Битмаска мьют-групп: 1 = группа заглушена (mute любого участника).
    std::atomic<uint32_t> muteGroupMask{0};
    // Явное включение мьют-группы кнопкой MUTEGROUP (0..7):
    // группа глушится и без mute участников. Независима от mute-флагов.
    std::atomic<uint32_t> muteGroupToggle{0};
    // Итог: (mute участника | явный toggle) — пишет recountMuteGroups().
    std::atomic<uint32_t> muteGroupMaskFinal{0};

    ModelArray<StripModel,  kMaxStrips> strips;
    ModelArray<BusModel,    kMaxBuses>  buses;
    ModelArray<AuxModel,    kMaxAuxes>  auxes;
    ModelArray<FxModel,     kMaxFx>     fx;
    ModelArray<OutputModel, kMaxOuts>   outs;
    MasterModel master;
    MonoMasterModel monoMaster;   // Main M/C

    // Версия модели: увеличивается любым структурным изменением (добавить/убрать/перепатчить).
    // Параметры версию не двигают.
    std::atomic<uint64_t> revision{0};

    void bumpRevision() noexcept { revision.fetch_add(1, std::memory_order_release); }
};

} // namespace mixg
