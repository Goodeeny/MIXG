// MIX.G — архитектурное решение.
// Headless live-микшер: чистый ALSA, веб-управление, native-DSP + CLAP-хост.
// Лицензия проекта: GPL-3.0-or-later (см. LICENSE и NOTICE).

# MIX.G — архитектура

[English](ARCHITECTURE.en.md) | **Русский**

**Статус документа:** v0.1 (M1+M2 реализованы).  
**Цели:** минимальная сквозная задержка, детерминированный RT-поток, стабильность при сбоях.  
**Стек:** C++17, ALSA (без JUCE), cpp-httplib + nlohmann/json, SPSC lock-free очереди.

---

## 1. Принципы

1. **Данные и управление разделены.** RT-поток не знает про HTTP/JSON; он исполняет готовые планы.
2. **Ни одного блокирующего примитива в RT.** Нет мьютексов, аллокаций, syscall'ов (кроме `snd_pcm_*`) и логирования.
3. **Управление — компилятор.** Любая структурная правка (добавить канал, слот, перепатчить) создаёт новый `Plan` и публикует его атомарно. RT видит новую версию на границе блока.
4. **Задержка = только физически необходимое.** Нет лишних мемкопий и промежуточных буферов на горячем пути.
5. **Ничего не теряется.** Сбой устройства/плагина ведёт к предсказуемой деградации (тишина/байпас/перезапуск).

---

## 2. Карта потоков

```
 Браузер(ы)
    │ HTTP/WS (не RT)
    ▼
 ┌──────────────────────────┐        ┌────────────────────────────┐
 │ CONTROL                  │ Plan   │ RT THREAD (SCHED_FIFO 80)   │
 │  • HTTP: Api.cpp         │ ─────▶ │  pcm_wait → readn           │
 │  • Session (модель)      │ atomic │  Plan::run (lock-free)      │
 │  • PlanCompiler          │ ◀───── │  writen                     │
 │  • ctrl-loop (2 мс)      │  Plan* │                             │
 └──────────────────────────┘        └────────────────────────────┘
```

| Поток | Приоритет | Что делает |
|---|---|---|
| `rt` | SCHED_FIFO 80 | `pcm_wait` → чтение входов → `Plan::run` → запись |
| `ctrl` | SCHED_OTHER | следит за `dirty_`, пересобирает и публикует новый `Plan` |
| `http` | SCHED_OTHER | cpp-httplib, один worker-пул |
| `main` | — | точка входа, `signal()` |

---

## 3. ALSA-слой (`src/alsa/AlsaEngine`)

Собственный тонкий слой над чистым ALSA (образец — `zita-alsa-pcmi`):

- **Параметры:** `rate`, `period` (кадры на блок), `periods` (3 по умолчанию), `inCh`, `outCh`.  
  Задержка = `periods × period / rate` = **3×64/48000 ≈ 4 мс**.
- **Формат:** `SND_PCM_FORMAT_FLOAT_LE`, `SND_PCM_ACCESS_RW_NONINTERLEAVED` — прямой `float*` без конвертации на горячем пути. При несовпадении устройство конвертирует в `plughw`.
- **XRun-политика:** `snd_pcm_readn`/`snd_pcm_writen` → при ошибке `snd_pcm_recover`, счётчик `xruns`.
- **Один и тот же поток** держит `capt_` и `play_` — никаких дополнительных потоков в RT-пути.
- **Capture-устройство может отсутствовать** (например, `null` для разработки) — движок всё равно работает, на вход подаёт тишину.
- **`sync`:** `snd_pcm_link`/общая clock — опция для full-duplex; в текущей версии не включена (устройства могут быть разными).
- **`enumerateDevices()`** — для `/api/devices`.

---

## 4. План: единица исполнения (`src/plan/Plan.*`)

```cpp
struct Plan {
    uint64_t revision;
    int sampleRate, period, maxFrames;
    std::vector<StripNodeState> strips;   // всё выделено заранее
    std::vector<int>            stripOrder;
    std::vector<BusNodeState>   buses;
    std::vector<int>            busOrder;
    std::vector<OutputNodeState> outs;
    float *masterL, *masterR;
    int   run(const float* const* in, int numIn, float* const* out, int numOut, int frames) noexcept;
};
```

`Plan::run` — единственный RT-вызов за блок:

1. **memset** выходов и мастер-шины;
2. для каждого стрипа **в порядке `stripOrder`**:  
   - вход (опциональная задержка, ring), `trim`, **цепочка вставок** (`n.desc->process`),  
   - **fader/pan с линейным ramp между блоками** (`curGainL/R`),  
   - PDC-линия, суммирование в мастер;
3. шины (заготовка, суммирование в мастер);
4. мастер: gain + мягкий клип;
5. **выходная матрица**: master L, master R, шины → физические выходы.

**Гарантии:** ни одной аллокации, ни одного мьютекса, только `memset`/`memcpy`/арифметика.

---

## 5. Компилятор плана (`src/plan/PlanCompiler.cpp`)

- Читает `EngineModel` **на control-стороне**.
- Аллоцирует все буферы (per-strip pre/post, PDC-линии, delay-линии, состояние ядер).
- Создаёт native-ядра (`gate`, `eq8`) по `SlotModel::type`.
- Возвращает `std::unique_ptr<Plan>` или ошибку.

**Native-ядра берутся из реестра `kNative`:**  
```cpp
{ "gate", &dsp::gateDesc }, { "eq8", &dsp::eq8Desc }
```

---

## 6. Публикация и жизненный цикл (`src/control/Session.cpp`)

```cpp
std::atomic<Plan*> live_;       // RT читает acquire
std::shared_ptr<Plan> published_;

// ctrl:
auto next = compiler_.compile(model_, live_.load(), &err);
live_.store(next.release(), release);

// RT:
Plan* p = live_.load(acquire);
p->run(...);
```

- **Старый план** живёт до следующего `recompile()`: RT-поток гарантированно закончил текущий блок раньше, чем ctrl увидел `dirty_` (тик 2 мс > два блока 64 сэмпла = 1.3 мс).
- **`emit_`** — атомарный флаг «публиковать план»: гарантирует, что при старте движка план уже собран, а при остановке RT сразу выдаёт тишину.

---

## 7. Модель (`src/plan/Model.h`)

Вся модель — `std::atomic` поля (fader, pan, mute, тип слота), из которых:

- **быстрые параметры** (fader, pan, trim, mute — strip/bus/master) пишутся функцией
  `Session::trySetStripParam()` сразу в атомики **опубликованного плана** (`control/FastPath.h`)
  и одновременно в модель (истину для будущих пересборок). Пересборка НЕ запускается,
  RT видит значение на границе периода. `revision` при этом не меняется;
- **структурные** (add/remove strip/slot, routing) — `bumpRevision()` + `requestRecompile()`.

Массивы модели — `ModelArray<T,N>` (`src/plan/ModelArray.h`), а не `std::array`:
у агрегатов с `std::atomic` нет неявного конструктора по умолчанию, и `std::array`
их не инициализирует (проверено: под оптимизацией элементы получали мусор).
Массивы узлов плана — `PlanArray<T>` (`src/plan/PlanArray.h`) по той же причине
(плюс узлы плана не мувабельны, а `std::vector` требует мувабельности для `resize`).

---

## 8. DSP-ядра (`src/dsp/Kernel.h`)

Descriptor-модель (образец — `omx-dsp`):

```cpp
struct KernelDesc {
    const char* type;
    const ParamDesc* params;  uint16_t n_params;
    const MeterDesc* meters;  uint16_t n_meters;
    uint32_t state_bytes;
    bool (*init)(void* st, int sr);
    void (*reset)(void* st);
    void (*set)(void* st, const float* values, bool bypass);
    void (*process)(void* st, float* L, float* R, PFrames n, const ScParams& sc);
    int  (*latency)(const void* st);
    float (*meter)(const void* st, int idx);
};
```

- Состояние выделяет **план**, ядро только инициализирует и обрабатывает.
- **Никакой виртуальности на сэмпл**, один вызов на блок.
- Реализованы `gate` (порог, диапазон, огибающая, hold, зона, гистерезис, sidechain-фильтр) и `eq8` (8 полос, RBJ, HP/LP с порядком).

---

## 9. HTTP API (`src/net/Api.cpp`)

| Метод | Endpoint | Что делает |
|---|---|---|
| GET  | `/api/status` | running, device, period, xrun, dsp-load, plan revision |
| GET  | `/api/devices` | список ALSA PCM |
| GET  | `/api/state` | стрипы, шины, слоты, маршруты |
| POST | `/api/engine/start` | открыть PCM, собрать план, запустить RT |
| POST | `/api/engine/stop` | тишина → остановка |
| POST | `/api/strip/add` | новый канал |
| POST | `/api/strip/remove` | удалить канал |
| POST | `/api/slot/add` | вставка native-ядра |
| POST | `/api/slot/remove` | удалить слот |
| POST | `/api/param` | fast-path: `{"target":"strip\|bus\|master","ch":N,"param":"faderDb","value":-6}` |

**Правило:** HTTP-поток **никогда** не пишет в RT. Только через модель → `touch()` → ctrl → новый `Plan`.

---

## 10. UI (`web/`)

Референс — `/home/goodeeny/Desktop/livemixer/.refs/ui-reference-approved.html`:

- **Токены темы:** `:root` — `--bg/--panel/--txt/--danger/--ok/--warn`, акценты `--a1..--a8`.
- **Стрип:** панорама-кноб → SOLO → LED клипа → `[метр | шкала | фейдер]` → MUTE → экран имени.
- **Элементы:** кноб (72–92 px, canvas), фейдер (трек-щель, заливка, круглая ручка), слайдер, кнопки, тумблеры, чекбоксы, select, метры.
- **Метр:** −60…+10 dB, зелёный ≤ −6, жёлтый ≤ 0, красный до +10.
- **Стиль:** тёмная объёмная «железка» (градиенты, inset-тени, цветные светодиоды).

---

## 11. Дорожная карта

| Этап | Содержание | Статус |
|---|---|---|
| **M1** ALSA | `AlsaEngine` (period 64, float, xrun), `main`, `/api/status` | ✅ |
| **M2** Plan | `Plan` + `PlanCompiler`, ctrl-поток, атомарная публикация | ✅ |
| **M3** DSP | `KernelDesc` + `gate`/`eq8`; fader/pan/trim в стрипе | ✅ (base) |
| **M4** Web | REST + UI (стрипы, фейдеры, метры), состояние | 🔄 |
| **M5** CLAP | `PluginBridge`, скан, insert в слот, state/params/метры/графики | ✅ |
| **M6** Stability | вынесенные модули (`.so` ABI), PDC, solo, sidechain | ✅ |
| **M7** LV2/VST3 | по тому же `PluginBackend` | ⏳ (план) |

---

## 12. Производительность (измерено)

| Конфигурация | мкс/блок | Бюджет 64 @ 48k | Нагрузка |
|---|---|---|---|
| 16 стрипов × 2 слота | 14.4 | 1333 мкс | **1.1 %** |
| 64 стрипа × 8 слотов | 352 | 1333 мкс | **26.4 %** |

Бюджет = `period / sampleRate`; тест: `./build/mixg_bench [strips] [slots] [period]`.
В бенчмарке слоты цикличны: `eq8` → `gate` → `comp` (каждое ядро — треть слотов).
Замеры: `eq8+gate` 205 мкс (15.4 %), `eq8+gate+comp` 352 мкс (26.4 %).

---

Ядро `EQ8` синхронизировано с `livemixer`:
8 статических полос (RBJ: peak/shelf/HP/LP/notch/all-pass, HP/LP с порядками 12/18/24 dB/oct) и 9-я **динамическая полоса** (band-pass с gain=0, параллельный band-gain, огибающая attack → hold → release, порог/ratio/range, sidechain BP/LP/HP). Параметры — 59 штук, id совместимы с UI livemixer (0..47 полосы, 48..58 динамика).

Ядро `Gate`: двухкурсовый гистерезис, мягкая зона в лог-домене, hold, sidechain-фильтр ключа; метры GR / envelope / open.

Ядро `Comp`: порог, ratio, attack/release, makeup, **soft-knee (квадратичная кривая)** и hold пика; sidechain-фильтр; метры GR / envelope; табличный log2 (4096 точек) для огибающей.

---

## 13. Известные ограничения текущей версии

1. ~~Fader через пересборку~~ — **готово**: параметры пишутся в атомики плана (`control/FastPath.h`).
2. ~~PDC заглушка~~ — **готово**: `PlanPdc.cpp` вычисляет задержки **всех** ветвей и
   дополняет короткие кольцами. Ядро `delay` даёт точную латентность через
   `KernelDesc::latency` сразу после `set` (не только после первого `process`).
3. ~~Шины не имеют входов~~ — **готово**: посылы (пре/пост), группы, иерархия шин
   (`PlanRouting.cpp`). Порядок шин — топологический (дети раньше родителей),
   петли в графе отвергаются с ошибкой компиляции.
4. ~~CLAP~~ — **готово** (хостинг, а не плагины): сканирование, загрузка, параметры,
   state, latency. LV2/VST3 — по тому же контракту `KernelDesc`.
5. **Web UI** — пока только статика и API, без живых метров через WS (WS — M4).
6. **Оба устройства должны стоять отдельно** (`--in`, `--out`): device может быть `null` для разработки.

### CLAP-хостинг (`src/clap/`)

- `Scanner` — находит `.clap` в `$CLAP_PATH`, `~/.clap`, `/usr/lib/clap`.
  Сканирование загружает библиотеку, читает дескрипторы и **выгружает** её.
- `PluginBridge` — `clap::Instance`: загрузка, активация, параметры, state, latency.
  Реализует `clap_host_t` и расширения `params`, `latency`, `log`.
- `ClapKernel` — **один** `KernelDesc` на все плагины. Добавление плагина не
  требует нового типа ядра: дескриптор берёт `Instance` из своего `State`.
- Тип слота: `clap:<path>:<plugin-id>`. Параметры не в снимке `Plan` (их
  количество динамическое) — снимок в `float[]` делает control-поток.
- События параметров — через `SpscQueue` (control → RT), без блокировок.
- `freeKernelState` знает о двух видах состояния (сырой буфер с выравниванием
  и `new State` у CLAP) — иначе ASan ловит `new-delete-type-mismatch`.

### Соло (`plan/Solo.h`)

- Соло — **приглушение**, а не отключение: не-соло получают `solo_mute_db`
  (по умолчанию −12 дБ, как `solo-mute-gain` в Ardour). Ответ на вопрос
  «почему не тишина» — из живого концерта: видно остальные источники.
- Счётчик `soloCount`, а не флаг: два соло не отменяют друг друга.
- Приоритет: **явный mute сильнее соло** (mute × soloAttn).
- Приглушаются и стрипы, и шины; соло шины не соло-ит её содержимое
  (традиционные консоли; в Ardour — то же без solo-isolate).
- Переключение соло — **fast-path**: план не пересобирается, `revision` не меняется.
  Уровень приглушения меняется через `/api/param` `{"target":"master","param":"soloMuteDb"}`.

### Маршрутизация и посылы

- **main** стрипа идёт РОВНО в одну точку: мастер (`groupAssign = -1`) или
  вход группы (`groupAssign = b`). Это же определяет, в какую ветку тратится PDC.
- **Посылы** (`sends[b]`, `sendPre[b]`) — дополнительные ветки той же точки.
  Пре-посыл берёт сигнал до фейдера/mute; пост-посыл — после.
  «Выключен» — уровень `kSendOffDb` (-200 дБ); нулевое значение = unity.
- **Иерархия шин**: `BusModel::outTarget`: `0` = мастер, `b+1` = шина `b`.
  Родитель считается учитывая всю глубину детей — PDC выравнивает обе ветки.
- **Цинтры**: любое изменение посыла/группы меняет топологию → `requestRecompile()`
  (в отличие от фейдеров, которые идут fast-path). Уровень посыла можно менять
  без пересборки (атомик), но добавление нового посыла — перестройка.

### Правила контракта ядра (усвоено на багах)

- `KernelDesc` — **позиционная** структура. `destroy` — **последнее** поле;
  вставляя его в середину, вы сдвигаете `set`/`process` и получаете молчаливое
  неверное поведение (например, `destroy` вызывал `reset`).
- Если `init` выделяет память (как `delay` — кольца задержки), `destroy` **обязан**
  её освобождать. `freeKernelState(desc, state)` — единственный правильный способ.
- `latency()` должен возвращать точное значение **сразу после `set`**, иначе PDC
  в компиляторе плана посчитает ноль и ветки разойдутся по фазе.
- Параметры слота живут в `SlotModel::values[]` (с `valueCount`) и применяются в
  `fillChain` до снятия `latencySamples`.

---

## 14. Структура репозитория

```
MIX.G/
├── CMakeLists.txt
├── extern/
│   ├── cpp-httplib/
│   └── json/                       # nlohmann/json (single_include)
├── src/
│   ├── main.cpp
│   ├── core/
│   │   ├── Types.h                # константы и псевдонимы
│   │   ├── SpcQueue.h             # lock-free SPSC
│   │   └── Dsp.h                  # db/lin, ramp, mix, denormals
│   ├── alsa/
│   │   ├── AlsaEngine.h
│   │   └── AlsaEngine.cpp
│   ├── dsp/
│   │   ├── Kernel.h               # descriptor
│   │   ├── Gate.h  / Gate.cpp
│   │   └── EQ8.h   / EQ8.cpp
│   ├── plan/
│   │   ├── Model.h
│   │   ├── Plan.h  / Plan.cpp
│   │   ├── PlanCompiler.h / PlanCompiler.cpp
│   ├── control/
│   │   ├── Session.h / Session.cpp
│   └── net/
│       ├── Api.h / Api.cpp
├── web/                           # статика (UI)
├── tests/
│   ├── bench.cpp
│   └── alsa_probe.c
└── systemd/                       # юнит (TODO)
```

---

## 15. Как работает «самое лучшее для минимальной задержки»

1. **Период 64 × 3** → 4 мс буфера; устройство держит 32/64 без xrun при PREEMPT_RT.
2. **RT-поток один** — никакого межпоточного планирования в hot-path.
3. **План линеаризован** — `run()` идёт по массиву `stripOrder`, никаких `switch`, никаких `dynamic_cast`.
4. **`float*` без конвертации** (RW_NONINTERLEAVED + FLOAT_LE), ноль лишних мемкопий.
5. **Native-ядра через function pointer на блок**, никаких vtable'ов на сэмпл.
6. **Publish-only structural changes**, fast-path для параметров.
7. **Denormals/FTZ** на потоке, `-fno-rtti -fno-exceptions` для RT-цели.
