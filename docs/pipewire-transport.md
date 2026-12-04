# MIX.G — транспорт PipeWire: состояние ветки B

Ревизия 2026-12-04. Ветка `feature/pipewire-transport`.

## Что сделано

| Компонент | Файл | Состояние |
|---|---|---|
| Интерфейс транспорта | `src/transport/AudioTransport.h` | ✅ |
| Конфиг транспорта | `src/transport/TransportConfig.h` | ✅ |
| Транспорт PipeWire | `src/transport/PwTransport.{h,cpp}` | ✅ собирается, узел в графе |
| Session без ALSA | `src/control/Session.*` | ✅ |
| CMake ветки | `CMakeLists.txt` | ✅ только PipeWire |
| RT-конфиги | `tools/pipewire/` | ✅ поставлены |

## Что работает (проверено)

- Узел `MIX.G` появляется в графе: `pw-cli ls Node`.
- Порты: 18 in + 18 out, формат `32 bit float mono audio`.
- `pw-link "MIX.G:out_1" "MIX.G:in_1"` — link создаётся.
- После link `process()` вызывается: `dur=64 rate=48000` — DSP идёт.
- Тесты: 23/23.

Вывод (кратко): узел и DSP работают, когда граф «живой».

## Что мешает проверить DSP на «полной» конфигурации

1. **XR18 не виден в PipeWire.** `libpipewire-0.3-modules` не установлен —
   нет ACP/udev-обработчика, который превращает ALSA-устройства в
   PipeWire-узлы. Без этого графу не к чему подключать выходы, и узел
   остаётся `suspended` (process не зовётся).
2. **Dummy-Driver/Freewheel-Driver в состоянии `suspended`** — в системе
   нет ни одного «железного» драйвера, который тикает граф. Когда есть
   хотя бы один link между «живым» плеером и нашим узлом (вручную),
   граф включается и `process()` зовётся (проверено self-loop'ом).

## Почему rtCpus в PwTransport отсутствует

В PipeWire uzel живёт в RT-потоке **демона**, а не в нашем `pw_thread_loop`.
`pthread_setaffinity_np` на нашем потоке не повлияет. Привязка делается
`CPUAffinity=0 1` в systemd-юните (см. `tools/pipewire/pipewire.systemd.conf`).
`loop.rt-prio` в свойствах узла применяется к нашему `pw_thread_loop` —
но не к RT-процессу фильтра. Это известное ограничение 1.4.2.

## Что нужно, чтобы запустить по-настоящему

```sh
# 1. Модули PipeWire для ALSA/USB-устройств (XR18 станет PipeWire-узлом)
sudo apt-get install -y libpipewire-0.3-modules wireplumber

# 2. (по желанию) консольные клиенты
sudo apt-get install -y pipewire-jack     # если нужен JACK API

# 3. Перезапустить сессию PipeWire
systemctl --user restart wireplumber pipewire

# 4. Проверить устройство
pw-cli ls Node | grep -i x18      # должен появиться XR18
pw-link -o | grep -i x18          # его выходы
```

Затем:

```sh
./build-pw/mixg --transport pipewire --in-ch 18 --out-ch 18 --period 64

# в другом терминале — соединить XR18 ↔ MIX.G
for c in $(seq 1 18); do
  pw-link "alsa_output:*" "MIX.G:in_$c" 2>/dev/null
  pw-link "MIX.G:out_$c" "alsa_input:*" 2>/dev/null
done
```

## Текущий статус

**Функционально ветка B готова к XR18**: узел создаётся с правильным
форматом, DSP крутится при непустом графе, `Session`/`API`/`UI` не знают,
какой транспорт под низом. Тесты зелёные.

**Не проверено вживую**  только одно — подключение к XR18, потому что
PipeWire у нас пока не видит ALSA-устройства (нет модулей).
