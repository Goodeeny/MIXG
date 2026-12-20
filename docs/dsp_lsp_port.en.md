# Do LSP kernels give speedup — and how much
[English](dsp_lsp_port.en.md) | [Русский](dsp_lsp_port.md)

A measured answer to “move everything to the fastest”: **not everything, but
almost everything**. Data — `tools/lsp/all_bench.cpp` (24 instances × 64 frames,
minimum of 3000 runs).

| provider / kernel | us/block | % of budget | ns/sample/channel |
|---|---|---|---|
| LSP Gate | 4.51 | 0.34% | 2.9 |
| **MIX.G Delay** | 4.75 | 0.36% | 3.1 |
| LSP Filter (1 band) | 5.7–6.0 | 0.43% | 3.8 |
| MIX.G Gate | 8.80 | 0.66% | 5.7 |
| **LSP Peq8 (IIR, 8 bands)** | 11.55 | 0.87% | 7.5 |
| **LSP Compressor** | 12.01 | 0.90% | 7.8 |
| MIX.G Comp | 44.29 | 3.32% | 28.8 |
| Calf Filter | 46.8–48.9 | 3.5–3.7% | 30.5–31.8 |
| MIX.G EQ8 | 70.6–74.9 | 5.3–5.6% | 46.0–48.7 |
| Calf Comp | 94.1 | 7.06% | 61.2 |

Budget — 1333 µs (24 instances, 64 frames).

## What can be ported and what cannot

| our kernel | LSP faster? | port | why |
|---|---|---|---|
| EQ8 | **×6.2** | ✅ | LSP has `dspu::Equalizer` (IIR) — 8 bands |
| Compressor | **×3.7** | ✅ with limits | LSP lacks our hold-in-the-same-form and SC filter |
| Gate | **×2.0** | ✅ with limits | LSP lacks our zone/hysteresis in the same form |
| Delay | ✗ (ours is faster) | ❌ | LSP has no simple stereo delay |
| DEQ1 | — | ❌ | does not exist yet; LSP has no “per-band dynamics” |

## A limitation more important than speed

LSP kernels have **their own parameter model**, and it does not match ours:

- `dspu::Gate`: `set_threshold(open, close)`, `set_zone`, `set_reduction`,
  `set_timings(attack, release)`, `set_hold`. Our fields `hyst` and
  “range in dB” are not there directly (range = `-20·log10(reduction)`).
- `dspu::Compressor`: `set_threshold(attack, release)`, `set_knee`,
  `set_ratio`, `set_boost_threshold`, `set_mode`, `set_hold`. **No
  sidechain filter** — SC in LSP is done outside (`dspu::Sidechain`).
- `dspu::Equalizer`: `set_params(id, filter_params_t)` — one filter at a time,
  plus `set_mode(EQM_IIR)`, `init(n, firRank, conv)`. **No 9th dynamic
  band** — that is our feature.

So “port everything” = either **lose features** (hold/hyst/SC/dynamic
band), or **write an adapter** that keeps part of the logic on our side and hands
the DSP to LSP. The second is not a “replacement”, it is a **hybrid**, and the gain is less
than the full ×6.2.

## Cost of connecting

`dsp-units` — ~5 MB of static code, pulls `lsp-common`, `lsp-lltl`,
`lsp-runtime` and `libsndfile`. License LGPL-3.0 — compatible, but this is
a **full dependency**, not a header. Build: `make config && make
fetch && make` (3 repositories).

## Pitfalls (hit during measurement)

1. **LSP**: `set_*()` are not applied without `update_settings()`. Without it
   the curve is zero → output 0.
2. **LSP**: `Equalizer::init(n, firRank, conv)` — firRank is mandatory even
   for IIR (we take 12, as in their plugin).
3. **LSP**: link **statically** (`.a`). In a `.so` the dsp-lib pointer table
   is local to each unit, `dsp::init()` from outside does not fill it —
   `compressor_x2_gain` stays nullptr.
4. **Calf**: `params_changed()` strictly before `activate()` (otherwise `attack=-1`
   → NaN in `linSlope`, forever).
5. **Calf**: `mix`/`makeup` are linear (0 = silence), `knee` goes into `sqrt()`
   (0 → inf → NaN; default 40000).
6. **Calf**: `set_sample_rate()` is the only way to set `srate`.

## Recommendation

1. **Do NOT port Delay** — it is ours and faster.
2. **EQ8**: the biggest gain (−59 µs for 24 channels). Port it, but
   **keep our 9th dynamic band** (LSP does not have it): 8 bands — LSP,
   9th — ours. This is no longer a “full replacement”, but a hybrid.
3. **Compressor/Gate**: port **only if you are ready to accept the loss** of the
   SC filter (compressor) and zone/hysteresis (gate). Otherwise our code
   stays, but is profiled further (the compressor is already −26% after
   optimization, see `profiling.md`).
4. **DEQ1** — our own code: LSP has no needed dynamics.

**Unambiguously on LSP: only EQ8 (and only the 8 static bands).**
