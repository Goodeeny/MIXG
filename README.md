# MIX.G

[English](README.en.md) | **Русский**

**Headless live-микшер для цифровой консоли**: C++17-движок на чистом ALSA (без JUCE, DPF, PipeWire как обязательного слоя), веб-интерфейс для планшета/мыши, минимальная сквозная задержка и детерминированный real-time поток. Один бинарь — сервер HTTP + аудио-движок; интерфейс открывается в браузере.

> ⚠️ **Проект в активной разработке.** API, формат сессий, набор плагинов и UI меняются без обратной совместимости; возможны ошибки, недоделанные функции и регрессии. Не используйте на ответственном живом выступлении без собственного тестирования.

> Подробная архитектура — [ARCHITECTURE.md](ARCHITECTURE.md). Заметки по LSP/Calf/Dragonfly — [docs/](docs) и [tools/lsp/README.md](tools/lsp/README.md).

### Скриншоты

**MIX** — стрипы каналов, мастер, боковая панель (SENDFX/SENDAUX/MUTEGROUP/VIEWGROUP), ряд чипов имён:

![MIX](docs/shots/mix.png)

**EDIT — EQ8** (вкладки слотов в subtop, кривая АЧХ ±24 дБ + RTA, полоса с обрезным фильтром 12/24/36 дБ/окт и динамической полосой, сайдчейн, пресеты):

![EDIT EQ8](docs/shots/edit-eq8.png)

**EDIT — GATE** (нативный гейт: IN meter, THR-фейдер, Levels — пики IN/OUT вверх и GR вниз, график Gate с кривой, метры GR/SC/OUT; секции Sidechain / Gate / Dry/Wet):

![EDIT GATE](docs/shots/edit-gate.png)

**EDIT — COMPRESSOR** (нативный компрессор: IN meter, THR-фейдер, Levels — пики IN/OUT вверх и GR вниз, график Compression с кривой и точкой входа/выхода, метры GR/SC/OUT; секции Sidechain / Compressor / Dry/Wet):

![EDIT COMPRESSOR](docs/shots/edit-comp.png)

**EDIT — AMP SIM** (порт усилителя из Bass.G: голоса Modern/Vintage/Crunch/Hi-Gain/Bass Clean/Vintage/Tube/Fuzz, выбор лампы tanh/12AX7/6L6/34/6V6 с выровненной громкостью, Drive/Tone/Dry-Wet; метры IN/OUT):

![EDIT AMP SIM](docs/shots/edit-ampsim.png)

**EDIT — CABINET IR** (IR-конвольвер кабинетов/ампов — график импульса, секции Impulse / Levels / Dry-Wet; метры IN/OUT):

![EDIT CABINET IR](docs/shots/edit-cabir.png)


## Возможности

### Микшер (модель)

- **Каналы** (моно; стерео-канал = два линкованных моно входа, в UI — один стрип): вход, гейт/EQ/динамика в слотах, сабгруппы, мьют-группы, задержка входа (мс/м/футы, энкодер с шагом 0.1 мс), фейдер, панорама, соло.
- **Сабгруппы (шины)** — посылы каналов, своя цепочка плагинов.
- **AUX** (мониторы) — только в физический выход; стерео-режим; «режим матрицы» (`post_master`) — питается мастером после мастер-цепи и выдаётся на физвыходы.
- **FX-шины** — посылы из каналов и сабгрупп, выход в мастер или физвыход, посыл в AUX.
- **Мастер** + дискретный **мастер-моно** (M/C: сумму, разность или режим по аналогии с X32); meters TP/K/M/S/I/LUFS, индикатор клипа (2 с удержание).
- **Правила посылов**: канал → сабгруппа/мастер/физвыход, канал → FX/AUX; сабгруппа → AUX; FX → AUX; AUX → никуда (только физвыход).
- **PDC** (компенсация задержек цепочек), **solo** (включая solo-in-place), **sidechain** (в т.ч. от другой полосы/канала), **глобальный TAP/BPM** для синхронизации delay.
- **Универсальный стрип**: один компонент работает в режимах канал / сабгруппа / FX / AUX / мастер / посыл (в т.ч. `sendFX`/`sendAUX` с независимыми уровнем и панорамой).
- **Многоканальный файловый плеер**: WAV/AIFF/FLAC/OGG → виртуальные входы `Плеер k` (physInput = 1000 + k, до 32 каналов файла), транспорт пуск/пауза/стоп/seek/loop, плейлисты (`~/.config/mixg/playlists/`), плейлист целиком декодируется в память с потоковым стартом (`decodedFrames`), бесшовное переключение треков (`autoPlay`). Экран PLAYER (канал файла: громкость/MUTE/SOLO, название запатченного канала, форма волны с прогрессом; долгий тап/клик по названию — назначение канала микшера), список треков плейлиста справа. **Состояние трека сохраняется индивидуально** для каждого файла в `~/.config/mixg/player/.peaks/<key>.pk` (формат `MGPK` v3: пики формы волны + патчинг каналов + микшер каналов `gain/mute/solo`); кнопка **SAVE PATCH** в транспорте (индикатор «несохранено»); при смене трека (в т.ч. бесшовном авто-переходе) патчинг и микшер поднимаются автоматически. Кэш пиков пересчитывается, если в нём только патчинг/микшер без пиков.
- **Уровни/технические**: блок 32…1024 сэмплов (по умолчанию 64; UI предлагает 32/48/64/96/128/192/256/512/1024, движок принимает до 8192), 32-bit float внутри, до 256 каналов входа/выхода, XR18 18×18, виртуальное устройство `snd-aloop` для стенда.

### DSP

**Встроенные нативные ядра** (контракт `KernelDesc`, `src/dsp`):

| Ядро | Назначение |
|---|---|
| `eq8` | 8 полос (gain ±24 дБ) + 9-я динамическая полоса (сайдчейн, кривая ключ-фильтра, RTA), обрезные HP/LP 12/24/36 дБ/окт, опционально ускорение через `lsp-dsp-units` (`-DMIXG_LSP_DSP=ON`) |
| `gate`, `comp` | нативные динамические ядра с независимыми attack/release/hold, sidechain, метры IN/SC/GR/OUT и «пиковая» панель Levels (пики IN/OUT вверх, GR вниз), Dry/Wet в дБ (заменяют архивные `lspgate`/`lspcomp`) |
| `rcomp` | R_COMPRESSOR: RMS-детектор с LP/HP-фильтрами входа, knee (2 ветки), pre-comp, auto make-up/release, dry/wet, limiter; UI как у `comp` + секция Detector |
| `delay`, `delayfx` | задержка с sync/divider от глобального BPM/TAP |
| `reverb` | алгоритмический реверб |
| `gen` | генератор сигнала (синус/шум — для тестов) |
| LSP-ядра: `lsplimiter`, `lspeq16`, `lspgeq32`, `lspmbcomp`, `lspdeesser` | порты алгоритмов LSP в нашем `KernelDesc` (на `lsp-dsp-units` 1.0.40); `lspcomp` и `lspgate` архивированы — заменены нативными `comp` и `gate` (см. `archive/`) |
| Calf-ядра: `calfchorus`, `calfphaser` | хорус / фейзер |
| Dragonfly-ядра: `dfhall`, `dfroom`, `dfearly`, `dfplate` | ревербы Dragonfly |
| `ircab` | IR-конвольвер кабинетов (гитара/бас) на `lsp-dsp-units::Convolver`; импульсы — `~/.config/mixg/ir/*.wav` (кабинеты + импульсы ампов в комплекте; свои — загрузкой в слоте), Dry/Wet (mix), метры IN/OUT |
| `ampsim` | симулятор усилителя (порт AmpBlock из Bass.G): 8 голосов (Modern/Vintage/Crunch/Hi-Gain + 4 басовых) с выровненной громкостью, Drive/Bass/Mid/Treble/Presence/Volume, насыщение tanh или табличные лампы 12AX7/6L6/EL34/6V6 (`src/dsp/valve/*.inc`, guitarix, GPL-2+), Dry/Wet, метры IN/OUT, ramp параметров (без щелчков при вращении) |
| `svtpreamp` | басовый преамп Ampeg SVT (порт SvtPreampBlock из Bass.G): тональный стек Ampeg (3-й порядок IIR) + табличный каскад 12AX7 + кабинетный срез 4.5 кГц, Dry/Wet, метры IN/OUT, ramp параметров |

**Внешние модули** (`plugins/*.so`, ABI `include/mixg_plugin.h`, версия 3): `mixg-lsp.so`, `mixg-calf.so`, `mixg-dragonfly.so`, `mixg-cab.so` — собираются вместе с проектом (при наличии `extern/*`) в `build/plugins/` и загружаются движком при старте; регистрируются наравне со встроенными ядрами (параметры, метры, графики/PLOT для UI).

**CLAP-хост** (`src/clap`): сканирование, загрузка, state/params, метры и графики от CLAP-плагинов, динамические графики для UI.

> Нативные `ampsim`/`svtpreamp` — порт DSP из проекта Bass.G (GPL-3.0+), исходники лежат в `src/dsp/AmpSim.*`, `src/dsp/SvtPreamp.*`, `src/dsp/ValveTables.h`.


### UI (веб, `web/ui/`)

- **Стартовый экран**: выбор HW-устройства (открытие с макс. числом входов/выходов), частота/блок, кнопка Start; прогресс сканирования плагинов (`boot-screen.js`, `start-dialog.js`). Движок по умолчанию не стартует сам — запускается из UI/API (`--no-start`).
- **Верхнее меню**: `MIX`, `CHANNELS`, `SUBGROUP`, `FX`, `AUX`, `PLAYER`, `SETTINGS` (вкладки в subtop): `CFG` (создание/список сущностей, +MONO/+STEREO), `ROUTING` (матрица IN/OUT, стерео-каналы `Ch-N (L/R)`), `AUDIO` (устройство, старт/стоп), `SCENE` (шоу/сцены), `THEME`. В шапке справа: суммарные метры, **DSP**, **PDC** (суммарная задержка системы в мс), **XRUN**.
- **MIX / VIEW** — стрипы выбранного набора; **EDIT** — CFG выбранного стрипа + 8 слотов (единый стиль, пустые слоты не сдвигаются), универсальный стрип, чипы навигации (выбранный канал слева, остальные в риббоне, мастер справа), боковая панель.
- **SENDFX / SENDAUX** — стрипы посылов каналов в выбранную шину, кнопки шин в subtop.
- **Пикер плагинов**: двух колоночный (фильтры по типу: нативные/CLAP, категории, производителю + поиск), динамически подхватывает новые ядра.
- **Графические UI плагинов**: EQ8/PEQ (RTA до 512 бинов, кривая АЧХ, GR-полоса от точки D, кривая ключ-фильтра, сайдчейн), GEQ (слайдеры на всю область), **Gate/Compressor** (IN meter, THR-фейдер, Levels — пики IN/OUT вверх и GR вниз, график с кривой, метры GR/SC/OUT; секции Sidechain / процесс / Dry-Wet), **Amp Sim / SVT Preamp / Cabinet IR** в том же стиле (IN/OUT метры, секции с кнобами и Dry/Wet), LSP/Calf/Dragonfly панели; кнобы, точки-ручки (drag = частота/гейн, pinch/колесо = добротность), единый размер и стиль, обновление метро/пиков в такт метрам (частота `meterHz`).
- **Пресеты плагинов** — панель над слотом в EDIT (сохранить/загрузить/удалить; файлы `~/.config/mixg/presets/<тип>/`).
- **Шоу и сцены** (SETTINGS → SCENE): шоу = набор сцен, сцена = снимок микса (звук + раскладка UI); создание/выбор шоу, сохранить/восстановить/переименовать/удалить сцену (`~/.config/mixg/shows/<шоу>/`).
- **PLAYER** — экран плеера (левая/правая половины): транспорт (PREV/PLAY/STOP/NEXT/LOOP, **SAVE PATCH**), каналы файла (кноб громкости, MUTE/SOLO, названия запатченного канала, форма волны/прогресс; долгий тап/клик — назначение канала), список треков плейлиста (autoPlay ▶/■, перетаскивание, перемещение, удаление, библиотека файлов) (плейлисты в `~/.config/mixg/playlists/`, состояние трека — в `~/.config/mixg/player/.peaks/`).
- **Тема**: `zed` (единственная) — View-слой отделён от логики (контракт: скелет элемента + визуал темы).
- Отключено контекстное меню (правый клик / долгий тап); управление мышью и пальцем; элементы умещаются в окне (без лишних скроллов).

## Сборка

```bash
# зависимости (один раз)
mkdir -p extern && git clone --depth 1 https://github.com/yhirose/cpp-httplib extern/cpp-httplib
mkdir -p extern/json && git clone --depth 1 https://github.com/nlohmann/json /tmp/nlohmann-json \
  && cp -r /tmp/nlohmann-json/single_include/nlohmann extern/json/
# CLAP SDK (extern/clap/include) уже в репозитории (MIT), clone не нужен

# опционально: внешние DSP-модули
sh tools/fetch_calf.sh          # extern/calf (LGPL-2.1)
sh tools/fetch_dragonfly.sh     # extern/dragonfly-reverb (GPL-3)
sh tools/lsp/fetch_lsp.sh       # lsp-dsp-units в ~/.cache/mixg/lsp-dspu

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
# опционально: -DMIXG_LSP_DSP=ON -DMIXG_LSP_DSP_ROOT=~/.cache/mixg/lsp-dspu
cmake --build build -j"$(nproc)"
```

Требования: ALSA (`libasound2-dev`), GCC 11+ / Clang 14+, CMake ≥ 3.22, `pkg-config`. Для LSP-модуля — `libsndfile`, `expat`.
Опции CMake: `MIXG_LSP_DSP` (ускорение EQ8 через lsp-dsp-units, статическая линковка), `MIXG_SPECTRUM_BINS` (бинов RTA, по умолчанию 512), `MIXG_SANITIZE`, `MIXG_TSAN`.

Внешние DSP-модули собираются только при наличии `extern/*` (иначе статус-сообщение и пропуск).

## Запуск

```bash
./build/mixg --in default --out default --period 64 --port 8080
# консольный режим без автозапуска аудио (устройство выбирается в UI/API):
./build/mixg --no-start --port 8080
# затем в браузере: http://localhost:8080/ui/index.html  (нужен http, не file://; /ui/ тоже работает)
```

> Без `--no-start` движок сразу пытается стартовать на `default → default` (48 kHz, блок 64);
> если устройство недоступно, сервер всё равно поднимается и ждёт его в фоне.
> С `--no-start` аудио не запускается — при открытии страницы показывается стартовый экран с выбором HW-устройства;
> устройство и частота/блок (32…1024) выбираются там, аудио стартует только по кнопке Start/из API.

| Флаг | Значение |
|---|---|
| `--in <pcm>` | ALSA capture (`default`, `hw:XR18`, `null`) |
| `--out <pcm>` | ALSA playback |
| `--period <n>` | кадров на блок (по умолчанию 64; UI — до 1024) |
| `--periods <n>` | число периодов буфера (по умолчанию 3) |
| `--in-ch` / `--out-ch` | число каналов (0 = авто по устройству) |
| `--transport <t>` | `alsa` (рекомендуется) или `pipewire` |
| `--rt-prio <n>` | SCHED_FIFO приоритет RT-потока (`0` = без SCHED_FIFO; не задан — 80) |
| `--rt-cpus <l>` | ядра для RT-потока; не задан — берутся `isolcpus` из `/proc/cmdline` |
| `--irq-cpus <l>` | привязка ALSA-потоков к ядрам |
| `--bind` / `--port` | адрес и порт HTTP |
| `--no-start` | только HTTP; движок стартует через API/UI |
| `--no-rt-tune` | не применять RT-тюнинг при запуске (по умолчанию — применяется, если есть root) |

В фоне:

```bash
sh run.sh                 # поднять
sh run.sh restart         # перезапустить
# XR18 (18×18, S32/48k) — 64 сэмпла, как в замерах и нагрузочных тестах:
sh run.sh restart --in plughw:0,0 --out plughw:0,0 --in-ch 18 --out-ch 18 --period 64
```

> **XR18 (Behringer, USB, S32, только 48 kHz).** Типичный запуск в консоли — `--in plughw:0,0 --out plughw:0,0 --period 64 --in-ch 18 --out-ch 18`.
> Движок сам подменяет `hw:` на `plughw:` для не-FLOAT устройств (конвертация libasound в S32/интерлив; прямой `hw:` с FLOAT тоже поддержан).
> Период: UI предлагает 32…1024, движок принимает до 8192 (девайс/plug-слой может навязать свой — тогда движок конвертирует кадры).
> На XR18 проверены 64/96/128: A/B-замер `tools/alsa_ab_results.md` — 0 xrun/drift (модель `wait`, без `snd_pcm_link`).
> Нагрузочные (0 xrun): 1 час @ 128 с полной синтетической нагрузкой (18 каналов, 5 сабгрупп, 5 AUX, 4 FX, мастер, RTA 512 бинов, ~32% DSP — `LOADTEST_1H_2026-12-10.md`); 1 ч 09 мин @ 64 на реальной модели пользователя (10 каналов, 3 шины, 2 FX, ~19 плагинов, 16-кан. плеер, внешняя нагрузка ~60% CPU — DSP ~5–8%, пик обработки 276/1333 мкс). Блок 48 проверен: стартует и держит 0 xrun после RT-тюнинга (часовой лог именно на 48 не сохранён).
> Стабильность на малых блоках 48/64 зависит от CPU-тюнинга (governor, C-states, IRQ xHCI на RT-ядрах — см. ниже): без него появляются xrun (`LOADTEST_10M_BLOCK64_2026-12-10.md`: 39 xrun до тюнинга → 0 после, `RT_TUNING_2026-12-10.md`), которые движок переживает (drop+prepare, без потери соединения). Известные ограничения/баги — в [LESSONS.md](LESSONS.md) и коммитах; проект в разработке.

### RT-стабильность (нужна для малых блоков 32–128)

Ключ к нулю xrun — RT-поток на **isolated ядрах** (`isolcpus`), CPU в `performance`, отключённые C-states и IRQ USB-карты на тех же ядрах, что и RT-поток. **Тюнинг применяется автоматически при запуске**: `sh run.sh` вызывает `sudo -n sh tools/rt_tune.sh` (если sudo без пароля; иначе — предупреждение), а сам бинарь `mixg`, запущенный от root (`sudo ./build/mixg …`), применяет его при старте — `governor=performance`, C-states off, IRQ xHCI на RT-ядра, `rt_runtime=-1`, `watchdog=0`, удержание `cpu_dma_latency=0`. Отключить: `MIXG_NO_RT_TUNE=1` или флаг `--no-rt-tune`. Вручную: `sudo sh tools/rt_tune.sh`. В `/proc/cmdline`:

```
isolcpus=0,1 nohz_full=0,1 rcu_nocbs=0,1 irqaffinity=2,3
```

Движок сам привязывает RT-поток к isolcpus (флаг `--rt-cpus` не обязателен). Если RT работает на неизолированных ядрах или IRQ xHCI на control-ядрах — периодические xrun (`snd_pcm_wait` ждёт 10–20 мс). В `tools/rt_tune.sh` есть известная оговорка: IRQ аудиокарты нужно вернуть на RT-ядра после общей настройки `irqaffinity`. Подробнее — [RT_TUNING_2026-12-10.md](RT_TUNING_2026-12-10.md), нагрузочные замеры — [LOADTEST_1H_2026-12-10.md](LOADTEST_1H_2026-12-10.md), [docs/stress-2026-12-03-2h-64smp.md](docs/stress-2026-12-03-2h-64smp.md).

### Стенд без железа (`snd-aloop`)

```bash
sh tools/virtual-device.sh start      # нужен sudo: modprobe snd-aloop
MIXG_SESSIONS=/tmp/s sh run.sh restart --in plughw:Loopback,1,0 --in-ch 4 --out default --period 256
sh tools/virtual-device.sh stop
```

Период держите равным буферу aloop (`modprobe snd-aloop` по умолчанию 256 кадров), иначе `plughw` уходит в переподключение и на метрах тишина. Генераторы шума для нагрузочных тестов — `tools/loadtest_*.py`, `tools/full_load_18.py`, `tools/load_full.py`.

## API (HTTP/JSON)

Все ответы — JSON; параметры POST — JSON-тело. Основные маршруты:

| Группа | Endpoints |
|---|---|
| Состояние | `GET /api/status`, `/api/state`, `/api/devices`, `/api/device/caps?id=`, `/api/routing`, `/api/plugins` |
| Движок | `POST /api/engine/start`, `/api/engine/stop`; `POST /api/tempo`; `POST /api/plugins/scan`, `GET /api/plugins/scan/status` |
| Модель | `POST /api/strip/add|remove`, `/api/bus/add`, `/api/aux/add`, `/api/fx/add`, `/api/entity/update|remove`, `/api/out/add`, `/api/output/patch`, `/api/output/set`, `/api/route` |
| Параметры | `POST /api/param` (быстрый путь: `{target,ch,param,value}` — atomic без пересборки плана) |
| Слоты | `POST /api/slot/add`, `/api/slot/add_plugin`, `/api/slot/remove`, `/api/slot/bypass`, `/api/slot/move`, `/api/slot/param`, `/api/slot/params`, `/api/slot/sidechain`, `/api/slot/state`, `/api/slot/state/upload`; `GET /api/slot/meters`, `/api/slot/plot`, `/api/slot/plots`, `/api/slot/capture`, `/api/slot/outputs` |
| Метры/спектр | `GET /api/meters`; SSE `GET /api/frames?hz=20` (все метры одним потоком); `GET /api/spectrum`, SSE `/api/spectrum/stream?kind=&ch=&slot=&hz=&bins=`, `POST /api/spectrum/tap` |
| Сессии/сцены | `GET /api/session/list`, `/api/session/layout`, `POST /api/session/save|load`, `DELETE /api/session/remove`, `POST /api/clip/clear` (старый формат; UI перешёл на шоу/сцены) |
| Шоу/сцены | `GET /api/show/list`, `POST /api/show/create|select`, `DELETE /api/show/remove?name=`; `GET /api/show/scene/list?show=`, `POST /api/show/scene/save|recall|rename`, `DELETE /api/show/scene/remove?show=&name=` |
| Пресеты | `GET /api/presets/list?type=`, `POST /api/presets/save|load`, `DELETE /api/presets/remove?type=&name=` |
| Плеер | `GET /api/player/status` (`decoded`, `streamDone`, `next`, `nextIndex`, `currentIndex`, `mix`), `POST /api/player/load` (multipart `file` или `{path}`), `/unload`, `/play`, `/pause`, `/stop`, `/seek {frame\|pos}`, `/loop {on}`, `/channel {ch,gain\|gain_db,mute,solo}` (сохраняется в трек), `/mix_reset`, `GET /api/player/waveform[?path=]`, `/library`; патчинг трека: `GET /api/player/patch`, `POST /api/player/patch/save\|apply`; `POST /api/player/upload`, `/load_from_playlist`, `/jump {index}`, `/next\|prev` |
| Плейлисты | `GET /api/playlist/list|get`, `POST /api/playlist/create|select|rename|add|remove_track|move_track`, `DELETE /api/playlist/remove` |

Пример:

```bash
curl -X POST localhost:8080/api/engine/start -H 'Content-Type: application/json' \
  -d '{"transport":"alsa","in_device":"plughw:Loopback,1,0","out_device":"default","rate":48000,"period":128,"in_ch":4}'
```

Метры: `GET /api/frames` — SSE-поток (весь кадр: метры/уровни всех каналов/шин/FX/AUX/мастера приходит одним пакетом; `hz` ограничен 1…60, по умолчанию 20) — меньше запросов по Wi-Fi. Спектр: SSE `/api/spectrum/stream` — по подписке (~20 FFT/с), `bins` от 16 до `MIXG_SPECTRUM_BINS` (по умолчанию 512).

## Тесты

```bash
cd build && ctest --output-on-failure          # ctest -N → ~35 тестов (больше с extern/*): eq8, gate,
                                               # comp, fx, routing, pdc, sidechain, solo, auxfx,
                                               # slotmove/slotparams, plan, fastpath, spectrum, clap,
                                               # session, cfgmodel, entityops, lsp_*/calf/dragonfly
python3 tests/api_smoke.py                     # HTTP API на null-I/O (карта не нужна)
```

Санитайзеры:

```bash
cmake -S . -B build-asan -DMIXG_SANITIZE=ON -DCMAKE_BUILD_TYPE=Debug && cmake --build build-asan && (cd build-asan && ctest)
cmake -S . -B build-tsan -DMIXG_TSAN=ON -DCMAKE_BUILD_TYPE=Debug && cmake --build build-tsan
```

## Структура

```
src/core      типы, DSP-утилиты, SPSC-очередь, отложенное освобождение, Spectrum (FFT/RTA)
src/alsa      ALSA-движок (mmap, xrun recovery) — единственный syscall-слой аудио
src/transport ALSA/PipeWire транспорт (PipeWire опционален)
src/dsp       нативные ядра: eq8, gate, comp, delay, delayfx, reverb, gen;
              LSP-ядра (Lsp*.cpp), Calf (Calf*.cpp), Dragonfly (Dragonfly*.cpp), GlobalTempo.h
src/plan      модель, компилятор плана, узлы исполнения (StripRun, BusRun, BusFxRun, AuxFxRun,
              SendMix, PlanRouting, PlanPdc), KernelRegistry (встроенные + внешние .so)
src/control   сессия: публикация плана атомарно, ctrl-поток, EntityOps, FastPath, SessionStore
src/net       HTTP/JSON API (Api*, ApiMixer, ApiEngine, ApiPlugins, ApiFrames, ApiSession, ApiClapState)
src/clap      CLAP-хост: Scanner, PluginBridge, ClapKernel
plugins/      внешние модули ABI (lsp, calf, dragonfly) → build/plugins/*.so
include/      mixg_plugin.h — C ABI внешних DSP-модулей
web/ui        веб-интерфейс (ES-модули + CSS тем)
tests         C++ поведенческие тесты, бенчмарки, API smoke, loadtest-скрипты
tools         нагрузочные тесты, виртуальное устройство, lsp/fetch, bench LSP
docs          архитектурные заметки (sidechain, mono-stereo, lsp_catalog, dsp_lsp_port, …)
```

## Лицензии и происхождение DSP

Проект распространяется под **GNU GPL-3.0-or-later** (файл `LICENSE`, оговорки — `NOTICE`).
GPL-3.0 выбрана как совместимая со всеми сторонними DSP-компонентами.

| Компонент | Происхождение | Лицензия | Как поставляется |
|---|---|---|---|
| `src/`, `web/ui`, собственные ядра (`eq8`, `gate`, `comp`, `delay`, `delayfx`, `reverb`, `gen`) | MIX.G (goodeeny) | **GPL-3.0-or-later** | исходники в репо |
| LSP-ядра (`Lsp*.cpp`) | LSP Plugins / `lsp-dsp-units` | **LGPL-3.0-or-later** (GPL-3.0) | отдельный модуль `mixg-lsp.so`; текст — `licenses/LGPL-3.0-LSP.txt` |
| Calf-ядра (`CalfChorus`, `CalfPhaser`) | Calf Studio Gear (`extern/calf`) | **LGPL-2.1-or-later** | отдельный модуль `mixg-calf.so`; текст — `licenses/LGPL-2.1-Calf.txt` |
| Dragonfly-ядра (`Dragonfly*`) | Dragonfly Reverb (`extern/dragonfly-reverb`) | **GPL-3.0** | отдельный модуль `mixg-dragonfly.so`; текст — `licenses/GPL-3.0-Dragonfly.txt` |
| `extern/clap/include` | CLAP SDK (free-audio, tag 1.2.2) | MIT | заголовки в репо |
| `extern/cpp-httplib` | yhirose | MIT | заголовки (на этапе сборки) |
| `extern/json` | nlohmann | MIT | заголовки (на этапе сборки) |

Практика: LGPL/GPL-библиотеки не линкуются в основной бинарь `mixg`; каждая живёт в собственном `.so`-модуле, загружаемом по C-ABI (`include/mixg_plugin.h`). При распространении бинарных модулей сопровождайте их исходниками и текстами лицензий (они лежат в `licenses/` и в `extern/*/COPYING|LICENSE`). CLAP-плагины (AmpForge/Bass.G) — внешние, в проект не входят.

---

Подробнее об архитектуре, компиляторе плана (PDC, solo, routing) — [ARCHITECTURE.md](ARCHITECTURE.md); заметки по опыту — [LESSONS.md](LESSONS.md); LSP-каталог и порт DSP — [docs/lsp_catalog.md](docs/lsp_catalog.md), [docs/dsp_lsp_port.md](docs/dsp_lsp_port.md).
