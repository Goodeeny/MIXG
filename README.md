# MIX.G

Headless live-микшер: **чистый ALSA** (без JUCE и DPF), веб-управление, минимальная
сквозная задержка, детерминированный RT-поток.

## Возможности

- ALSA-движок: период 64 кадра, `FLOAT_LE`, non-interleaved, восстановление после xrun
- Исполняемый план (`Plan`), публикуемый атомарно; RT-цикл без аллокаций и блокировок
- Native-DSP: `eq8` (8 полос + динамическая), `gate`, `comp`
- Матрица выходов, фейдеры, панорама, PDC-линии
- HTTP/JSON API; плагины (CLAP/LV2/VST3) — в дорожной карте

Подробнее — [ARCHITECTURE.md](ARCHITECTURE.md).

## Сборка

```bash
# зависимости (один раз)
mkdir -p extern && git clone --depth 1 https://github.com/yhirose/cpp-httplib extern/cpp-httplib
mkdir -p extern/json && git clone --depth 1 https://github.com/nlohmann/json /tmp/nlohmann-json \
  && cp -r /tmp/nlohmann-json/single_include/nlohmann extern/json/

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
```

Требования: ALSA (`libasound2-dev`), GCC 11+ / Clang 14+, CMake ≥ 3.22.

## Запуск

```bash
./build/mixg --in default --out default --period 64 --port 8080
```

| Флаг | Значение |
|---|---|
| `--in <pcm>` | ALSA capture-устройство (`default`, `hw:XR18`, `null`) |
| `--out <pcm>` | ALSA playback-устройство |
| `--period <n>` | кадров на блок (по умолчанию 64) |
| `--rt-cpus <l>` | ядра для RT-потока — ДОЛЖНЫ быть isolcpus (пример `0,1`) |
| `--bind` / `--port` | адрес и порт HTTP |
| `--no-start` | только HTTP; движок стартует через API |

### RT-стабильность (обязательно для 64/96 сэмплов)

Ключ к нулю xrun — RT-поток на **isolated ядрах** (`isolcpus`). В ядре:

```
isolcpus=0,1 nohz_full=0,1 rcu_nocbs=0,1 irqaffinity=2,3
```

Затем запуск с `--rt-cpus 0,1` (те же ядра, что isolcpus). Если RT-поток
работает на неизолированных ядрах вместе с xHCI IRQ — периодические xrun
(`snd_pcm_wait` ждёт 10–20 мс). На изолированных: max_wake ~3 мс, 0 xrun.

Фоновый запуск (переживает закрытие терминала):

```bash
sh run.sh                 # поднять
sh run.sh restart         # перезапустить
```

### Многоканальный вход (4×4)

Движок работает с любым числом каналов входа: при `in_ch:4` сам создаёт
4 канала (CH1…CH4) с физическими входами 0…3. В окне «Настройки → Аудио»
есть селекторы «Входов/Выходов»; или через API:

```bash
curl -X POST localhost:8080/api/engine/start -H 'Content-Type: application/json' \
  -d '{"in_device":"hw:Loopback,1,0","out_device":"default","rate":48000,"period":128,"in_ch":4}'
```

### Виртуальное устройство 4×4 (стенд без железа)

`snd-aloop` + встроенный генератор `siggen`: CH1 синус 440 Гц −6 дБ,
CH2 синус 1 кГц −18 дБ, CH3 kick, CH4 snare.

```bash
sh tools/virtual-device.sh start      # нужен sudo: modprobe snd-aloop
MIXG_SESSIONS=/tmp/s sh run.sh restart --in plughw:Loopback,1,0 --in-ch 4 --out default --period 256
sh tools/virtual-device.sh stop
```

`hw:Loopback,0,0` — сюда пишет генератор, `hw:Loopback,1,0` — отсюда
читает MIX.G (одни и те же 4 канала). Период держите равным буферу
aloop (256): иначе `plughw` уходит в переподключение и на метрах тишина.

## API

| Метод | Endpoint |
|---|---|
| GET  | `/api/status`, `/api/devices`, `/api/state` |
| POST | `/api/engine/start`, `/api/engine/stop` |
| POST | `/api/strip/add`, `/api/strip/remove` |
| POST | `/api/slot/add`, `/api/slot/remove` |
| POST | `/api/param` |

## Тесты

```bash
cd build && ctest --output-on-failure
```

Санитайзеры:

```bash
cmake -S . -B build-asan -DMIXG_SANITIZE=ON -DCMAKE_BUILD_TYPE=Debug && cmake --build build-asan
cd build-asan && ctest
cmake -S . -B build-tsan -DMIXG_TSAN=ON -DCMAKE_BUILD_TYPE=Debug && cmake --build build-tsan
```

## Структура

```
src/core      типы, DSP-утилиты, SPSC-очередь, отложенное освобождение
src/alsa      движок (единственный syscall-слой)
src/dsp       ядра: eq8, gate, comp (контракт KernelDesc)
src/plan      модель, компилятор, узлы и их исполнение
src/control   сессия: публикация плана, ctrl-поток
src/net       HTTP API
tests         поведенческие тесты и бенчмарк
```
