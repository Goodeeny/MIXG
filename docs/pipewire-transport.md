# MIX.G × PipeWire — рабочие настройки и найденные грабли

[English](pipewire-transport.en.md) | **Русский**

Ревизия 2026-12-04, ветка `feature/pipewire-transport`, XR18 18×18 @ 48k.

## Итоговое состояние

```
proc   22 µs  |  max 97 µs  |  xruns 0  |  линков 36  |  dur=64 стабилен
```

## Файлы и что они делают

| Файл | Куда | Зачем |
|---|---|---|
| `tools/pipewire/99-mixg.conf` | `~/.config/pipewire/pipewire.conf.d/` | **quantum зафиксирован 64** (min=max=force), quantum-locked |
| `tools/pipewire/wireplumber/51-mixg-xr18.conf` | `~/.config/wireplumber/wireplumber.conf.d/` | XR18 `priority.driver=1000000` выше Dummy-Driver |
| `tools/pipewire/pipewire.systemd.conf` | `~/.config/systemd/user/pipewire.service.d/` | `CPUAffinity=0 1` — RT-потоки на изолированные ядра |
| `tools/pipewire/install.sh` | — | ставит первые два + systemd drop-in |
| `tools/pipewire/link_xr18.sh` | — | 36 линков XR18 ↔ MIX.G |

## Грабли (по порядку, с симптомами)

### 1. Конфиг в `pipewire.conf.d/` перезаписывает, а не дополняет

Симптом: `pipewire: could not load mandatory module "libpipewire-module-protocol-native"`,
`status=239/CACHE_DIRECTORY`, демон не стартует.

Причина: если написать `context.modules = [...]` в drop-in, он **заменяет**
весь список модулей базового конфига.

Правило: в drop-in — только `context.properties`. `context.modules`
не трогать.

### 2. `PW_KEY_FORMAT_DSP` — не произвольная строка

Симптом: узел есть, порты есть, но `process()` никогда не зовётся,
узел `suspended`.

Причина: `pw_properties_new(PW_KEY_FORMAT_DSP, "32 bit float planar")` —
неверное имя DSP-формата. Правильно: **`"32 bit float mono audio"`**
(один planar-плейн на порт).

### 3. `pw_filter_connect` + `pw_filter_set_active`

Симптом: после connect узел в состоянии SUSPENDED, `process()` не идёт.

Причина: connect создаёт узел, но не активирует. Нужен явный
`pw_filter_set_active(filter, true)` под `pw_thread_loop_lock`.

### 4. Узел без линков не получает тик

Симптом: узел `running`, но `pw-top` показывает `QUANT 0`, `proc = 0`.

Причина: в графе без единого «живого» драйвера (Dummy/Freewheel
`suspended`) ничего не тикает. Лечится линками к реальной карте.

### 5. XR18 был не драйвером графа

Симптом: `spa.alsa: hw:0c: follower delay:299 target:96 resync` каждые
2–20 секунд → **щелчки при xruns = 0**.

Причина: `Dummy-Driver` (программный таймер) имел
`priority.driver = 200000`, XR18 — 1000. Граф тикал от Dummy, а карта
шла на своём кварце; два генератора расходятся → resync.

Решение: `priority.driver = 1000000` у XR18 через WirePlumber.

### 6. `api.alsa.period-size` ломает quantum

Симптом: **хрип при xruns = 0**, `dur=64` в начале, `dur=32` через время.

Причина: `api.alsa.period-size = 64` заставил PipeWire тикать половиной
кванта. DSP выделил буферы под 64 и получал блоки по 32.

Решение: **не задавать** period-size у карты; зафиксировать quantum
(min=max=force=64, quantum-locked).

### 7. Порты создаются раньше, чем применяется конфиг

Симптом: `--in-ch 18`, а у узла 2 порта; `pw-link` соединяет только 4 из 36.

Причина: если PipeWire ещё не готов (или карта не появилась), ранний
`open()` уходит в fallback с дефолтными 2 каналами.

Решение: запускать движок после того, как `pw-cli ls Node` показывает
XR18; либо проверять `in_ch/out_ch` в `/api/status` после старта.

## Проверка после изменений

```sh
# квант не прыгает
grep -o "dur=[0-9]*" /tmp/mixg.log | sort -u     # должно быть только dur=64

# resync нет
journalctl --user -u pipewire --since "-2min" | grep -c resync   # 0

# линки на месте
pw-link -l | grep -c MIX.G                                      # 72 (36 линков × 2 строки)

# DSP
curl -s localhost:8080/api/status | python3 -m json.tool | grep -E "xruns|proc"
```
