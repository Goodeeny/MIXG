# A/B сравнение ALSA duplex-транспортов на XR18 (hw:0,0, S32, mmap-int)

Дата: 2026-12-06. Карта: Behringer XR18 (18×18, 48 kHz), прямой ALSA (PipeWire остановлен).
Инструмент: `tools/duplex_bench.cpp`. Бюджет периода = period/48000.

## Режимы

- **`wait` (модель JACK2):** `snd_pcm_wait(play, -1)` → `mmap_readi(cap)` → `mmap_writei(play)`.
  Одно ожидание на драйвере (выход), вход читается по avail.
- **`link` (модель RtAudio):** `snd_pcm_link(cap, play)` + `snd_pcm_wait(play)`.
- **`link-rw` (чистый RtAudio):** `snd_pcm_link(cap, play)` + блокирующие `readi`/`writei`, без wait.

## Результаты

| Режим | period | xrun | drift (in-out) | late2x | Вердикт |
|---|---|---|---|---|---|
| wait | 64 | **0** | **0** | 1 | ✅ стабильно |
| wait | 96 | **0** | **0** | 2 | ✅ стабильно |
| wait | 128 | **0** | **0** | 1 | ✅ стабильно |
| link | 64 | **6 672 406** | — | 0 | ❌ snd_pcm_wait(play) сразу ошибка, холостой цикл |
| link | 64 (p.4) | зависание в первом wait | — | — | ❌ |
| link-rw | 64 | 0 блоков / зависание в readi | — | — | ❌ capture не стартует |
| link-rw | 128 | 0 блоков / зависание | — | — | ❌ |

## Вывод

1. **`snd_pcm_link` на XR18 не даёт рабочего duplex** — оба link-варианта зависают
   (вход не стартует / выход не запускается как драйвер в linked-группе).
   Причина: XR18 (USB, оба endpoint'а ASYNC) — capture и playback это два независимых
   USB-потока; ядро-link срабатывает на уровне handle (rc=0), но фаза start не связывается.

2. **`wait`-модель (JACK2) стабильна на всех периодах 64/96/128: 0 xrun, drift=0.**

## Решение

Реализовать в `AlsaEngine` модель `wait`:
- одно `snd_pcm_wait(play_)` на цикл (драйвер — выход),
- вход читать тем же периодом (mmap-int / readi) без второго блокирующего ожидания,
- **не** использовать `snd_pcm_link`.

Это устраняет двойное ожидание (причину 16 мс max_wake и xrun) и совпадает
с проверенным baseline.

## Итоговая реализация (внедрено)

В `AlsaEngine::threadMain`:
- **одно** `snd_pcm_wait(play_)` в начале цикла (выход = драйвер такта);
- вход читается **неблокирующе** по `snd_pcm_avail_update` (take = min(avail, period)) —
  это убирает второе неявное ожидание внутри `mmap_readi` (модель JUCE);
- `mmapRead`/`mmapWrite`/`readInterleaved`/`writeInterleaved` больше не вызывают свой wait;
- НЕ используется `snd_pcm_link`; открытие nonblocking (без NONBLOCK).

## Замеры на реальном движке (XR18, прямой ALSA)

| period | прогон | xruns | late_2x | max_gap | DSP | recover |
|---|---|---|---|---|---|---|
| 64 | 2.5 мин | 1 (стартовый) | 0 | 0 | 0.72% | 1 |
| 128 | 2 мин | 1 (стартовый) | 0 | 0 | 0.62% | 1 |

Было при двойном ожидании: 8+ xrun за 60 с, max_wake ~16 мс.
Теперь: xrun только единичный стартовый, steady-state чистый.
