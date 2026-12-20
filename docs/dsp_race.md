# Замер всех DSP: наши ядра, LSP, Calf

[English](dsp_race.en.md) | **Русский**

Ревизия 2026-12-03. Машина: Intel N150, gcc 14, `-O3 -march=native`.
Инструмент: `tools/lsp/all_bench.cpp`, сборка `tools/lsp/build_race.sh`.

## Условия (одинаковые для всех)

- стерео-вставка, блок **64 кадра**, 48 кГц;
- **24 инстанса** (типичная сцена 24 каналов), последовательно;
- вход: синус, амплитуда 0.25 (выше порогов, гейты открыты, компрессоры сжимают);
- минимум из 3000 прогонов (убирает шум планировщика);
- бюджет 24 инстансов при 64 кадрах: **1333 µs**.

## Результаты

| провайдер / ядро | us/блок | % бюджета | ns/сэмп/канал |
|---|---|---|---|
| LSP Gate | 4.51 | 0.34% | 2.9 |
| MIX.G Delay | 4.75 | 0.36% | 3.1 |
| LSP Filter (1 полоса) | 5.7–6.0 | 0.42–0.45% | 3.7–3.9 |
| **MIX.G Gate** | 8.80 | 0.66% | 5.7 |
| LSP Peq8 (IIR, 8 полос) | 11.55 | 0.87% | 7.5 |
| **LSP Compressor** | 12.01 | 0.90% | 7.8 |
| **MIX.G Comp** | 44.29 | 3.32% | 28.8 |
| Calf Filter | 46.8–48.9 | 3.5–3.7% | 30.5–31.8 |
| **MIX.G EQ8** | 70.6–74.9 | 5.3–5.6% | 46.0–48.7 |
| Calf Comp | 94.1 | 7.06% | 61.2 |

## Что это значит

1. **EQ: LSP быстрее нашего в ~6.2×** (11.55 vs 70.6 µs). Это больше, чем
   ×4.2, замеренный раньше — там был только biquad, здесь честный
   `dspu::Equalizer` (8 полос IIR) против нашего EQ8 с 9-й динамической
   полосой (она выключена, но проверяется).

2. **Компрессор: LSP в 3.7× быстрее нашего** (12.0 vs 44.3 µs). Наш
   компрессор после оптимизации (см. `profiling.md`) всё равно самый
   дорогой из наших ядер. LSP `dspu::Compressor` — 7.8 ns/сэмп/канал.

3. **Гейт: LSP в 2× быстрее** (4.5 vs 8.8 µs).

4. **Calf — самый медленный** из трёх во всём: компрессор 94 µs (в 7.8×
   дороже LSP), фильтр 47 µs. Объяснимо: CalF — 2014-й, без SIMD-оптимизации
   под текущие CPU, и сигнатура `process(offset, nsamples, ...)` с проверками
   и crossfade на блок.

5. **Delay: наш 4.75 µs — единственное ядро, где мы близки к LSP-лидеру**
   (LSP Filter одной полосы 5.7).

## Выводы для MIX.G

| Если нужно | Брать | Выигрыш |
|---|---|---|
| Максимум скорости EQ | LSP Peq8 | −59 µs на 24 канала (5.3% → 0.87%) |
| Максимум скорости компрессора | LSP Compressor | −32 µs (3.3% → 0.9%) |
| Гейт | LSP Gate | −4.3 µs |
| Ничего | Calf | везде медленнее, EOL |

**Но:** LSP-адаптация требует `dsp-units` (статически ~5 МБ кода, тянет
`lsp-common/lltl/runtime` и `libsndfile`). Это не «добавить заголовок», это
полноценная зависимость. Для DEQ1 (1 полоса + своя динамика) LSP не нужен —
у него нет нужного типа динамики.

## Как воспроизвести

```sh
# 1) зависимости (один раз)
git clone --depth 1 https://github.com/lsp-plugins/lsp-dsp-lib.git /tmp/lsp-dsp
cd /tmp/lsp-dsp && make config && make fetch && make -j2
git clone --depth 1 https://github.com/lsp-plugins/lsp-dsp-units.git /tmp/lsp-dspu
cd /tmp/lsp-dspu && make config && make fetch && make -j2
git clone --depth 1 https://github.com/calf-studio-gear/calf.git /tmp/calf-src
cd /tmp/calf-src && cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
    -DWANT_GUI=OFF -DWANT_JACK=OFF -DWANT_LV2=OFF -DWANT_LV2_GUI=OFF \
    -DWANT_SORDI=OFF -DBUILD_SHARED_LIBS=OFF -DCMAKE_CXX_FLAGS=-I/tmp/calf-stub \
  && make -C build -j2

# 2) забег
sh tools/lsp/build_race.sh && ./build/mixg_race
```

## Ловушки при подключении сторонних DSP (набито на практике)

1. **LSP**: `set_*()` **не применяет** настройки, пока не вызван
   `update_settings()`. Без него кривая нулевая → выход 0.
2. **LSP**: `dspu::Equalizer::init(nFilters, firRank, convolver)` — firRank
   обязателен даже для IIR-режима (берём 12, как в их плагине).
3. **LSP**: библиотеку нужно линковать **статически** (`.a`): в `.so`
   указатели dsp-lib — локальные для каждой единицы, `dsp::init()` из
   программы их не заполняет.
4. **Calf**: **`params_changed()` строго ДО `activate()`**. `activate()`
   сам гоняет `process()` для сброса, и с `attack = -1` (дефолт) даёт NaN,
   залипающий в `linSlope`.
5. **Calf**: `mix` и `makeup` — **линейные множители** (1.0 = «нормально»,
   0 = тишина/обход). `knee` — **в квадрате** внутрь `sqrt()`; knee = 0
   даёт `linKneeStart = inf` → NaN. Дефолт их benchmark: `knee = 40000`.
6. **Calf**: `set_sample_rate()` — единственный способ задать `srate`
   (прямое присваивание поля не работает).
