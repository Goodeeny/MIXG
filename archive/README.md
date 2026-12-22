# Archive — отключённые/заменённые модули MIX.G

Здесь лежит код, выведенный из сборки и активного UI. Он сохранён для истории
и возможного возврата — в движок он не компилируется и в списке плагинов не
появляется.

## LSP-компрессор (`lspcomp`)

| файл | что это |
|------|---------|
| `dsp/LspComp.cpp`, `dsp/LspComp.h` | ядро LSP-компрессора (порт lsp-dsp-units) |
| `ui/native-lspcomp.js` | его отдельный UI |

**Почему:** заменён собственным нативным компрессором `comp`
(`src/dsp/Compressor.cpp`, `web/ui/native-comp.js`) — с той же моделью
баллистики/кривой LSP, но с метрами in/sc/out, историей для графика уровней
(`capture`), встроенным сайдчейном и dry/wet.

**Что было отключено при архивации:** регистрация в `plugins/lsp/LspModule.cpp`,
исходники в цели `mixg-lsp` (`CMakeLists.txt`), имя в `KernelRegistry.cpp`,
ветка рендера в `web/ui/edit-screen.js`, тест `lspcomp` в
`tests/lsp_mono_test.cpp`.

**Возврат:** перенести файлы обратно в `src/dsp/` и `web/ui/`, вернуть строки
`LspComp` в `CMakeLists.txt` и `LspModule.cpp`, импорт/ветку в `edit-screen.js`.
Сессии со слотами `lspcomp` после архивации: слот не находит ядро и проходит
транспарентно (bypass) — замените его на `comp`.

## LSP-гейт (`lspgate`)

| файл | что это |
|------|---------|
| `dsp/LspGate.cpp`, `dsp/LspGate.h` | ядро LSP-гейта (порт lsp-dsp-units) |
| `tests/lsp_gate_hang_test.cpp` | регрессия зависания (перевёрнутые пороги) |

Своего отдельного UI у `lspgate` не было — он рисовался общим
`native-lsp`-экраном.

**Почему:** заменён собственным нативным гейтом `gate`
(`src/dsp/Gate.cpp`, `web/ui/native-gate.js`) — двухкурсовый гистерезис и
мягкая зона как в LSP, но с метрами in/sc/out, историей для графика уровней
(`capture`), встроенным сайдчейном (key/filter/Freq/Q/Gain), dry/wet и UI по
образцу `comp`.

**Что было отключено при архивации:** регистрация в `plugins/lsp/LspModule.cpp`,
исходники в `mixg-lsp` и тест `mixg_lsp_mono_test` (`CMakeLists.txt`), тест
`mixg_lsp_gate_hang_test` (перенесён сюда же), имя в `KernelRegistry.cpp`,
блок `lspgate` в `tests/stereo_path_test.cpp`, строка в `tests/api_smoke.py`,
упоминания в `web/ui/edit-screen.js`.

**Возврат:** вернуть `LspGate.cpp/.h` в `src/dsp/`, дописать их в `CMakeLists.txt`
(цели `mixg-lsp` и `mixg_lsp_mono_test`) и `plugins/lsp/LspModule.cpp`, вернуть
имя в `KernelRegistry.cpp`. Старые слоты `lspgate` в сессиях без ядра проходят
транспарентно — замените на `gate`.
