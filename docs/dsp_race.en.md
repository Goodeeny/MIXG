# Bench of all DSP: our kernels, LSP, Calf
[English](dsp_race.en.md) | [Русский](dsp_race.md)

Revision 2026-12-03. Machine: Intel N150, gcc 14, `-O3 -march=native`.
Tool: `tools/lsp/all_bench.cpp`, build `tools/lsp/build_race.sh`.

## Conditions (identical for all)

- stereo insert, block **64 frames**, 48 kHz;
- **24 instances** (a typical 24-channel scene), sequentially;
- input: sine, amplitude 0.25 (above thresholds, gates open, compressors compress);
- minimum of 3000 runs (removes scheduler noise);
- budget of 24 instances at 64 frames: **1333 µs**.

## Results

| provider / kernel | us/block | % of budget | ns/sample/channel |
|---|---|---|---|
| LSP Gate | 4.51 | 0.34% | 2.9 |
| MIX.G Delay | 4.75 | 0.36% | 3.1 |
| LSP Filter (1 band) | 5.7–6.0 | 0.42–0.45% | 3.7–3.9 |
| **MIX.G Gate** | 8.80 | 0.66% | 5.7 |
| LSP Peq8 (IIR, 8 bands) | 11.55 | 0.87% | 7.5 |
| **LSP Compressor** | 12.01 | 0.90% | 7.8 |
| **MIX.G Comp** | 44.29 | 3.32% | 28.8 |
| Calf Filter | 46.8–48.9 | 3.5–3.7% | 30.5–31.8 |
| **MIX.G EQ8** | 70.6–74.9 | 5.3–5.6% | 46.0–48.7 |
| Calf Comp | 94.1 | 7.06% | 61.2 |

## What it means

1. **EQ: LSP is ~6.2× faster than ours** (11.55 vs 70.6 µs). This is more than
   the ×4.2 measured earlier — there it was only a biquad, here an honest
   `dspu::Equalizer` (8 IIR bands) versus our EQ8 with the 9th dynamic
   band (it is off, but checked).

2. **Compressor: LSP is 3.7× faster than ours** (12.0 vs 44.3 µs). Our
   compressor after optimization (see `profiling.md`) is still the most
   expensive of our kernels. LSP `dspu::Compressor` — 7.8 ns/sample/channel.

3. **Gate: LSP is 2× faster** (4.5 vs 8.8 µs).

4. **Calf is the slowest** of the three everywhere: compressor 94 µs (7.8×
   more expensive than LSP), filter 47 µs. Explainable: Calf is from 2014, without SIMD optimization
   for current CPUs, and the signature `process(offset, nsamples, ...)` with checks
   and crossfade per block.

5. **Delay: ours at 4.75 µs is the only kernel where we are close to the LSP leader**
   (LSP single-band Filter 5.7).

## Conclusions for MIX.G

| If you need | Take | Gain |
|---|---|---|
| Maximum EQ speed | LSP Peq8 | −59 µs for 24 channels (5.3% → 0.87%) |
| Maximum compressor speed | LSP Compressor | −32 µs (3.3% → 0.9%) |
| Gate | LSP Gate | −4.3 µs |
| Nothing | Calf | slower everywhere, EOL |

**But:** the LSP adaptation requires `dsp-units` (statically ~5 MB of code, pulls
`lsp-common/lltl/runtime` and `libsndfile`). This is not “add a header”, it is
a full dependency. For DEQ1 (1 band + own dynamics) LSP is not needed —
it lacks the needed dynamics type.

## How to reproduce

```sh
# 1) dependencies (once)
git clone --depth 1 https://github.com/lsp-plugins/lsp-dsp-lib.git /tmp/lsp-dsp
cd /tmp/lsp-dsp && make config && make fetch && make -j2
git clone --depth 1 https://github.com/lsp-plugins/lsp-dsp-units.git /tmp/lsp-dspu
cd /tmp/lsp-dspu && make config && make fetch && make -j2
git clone --depth 1 https://github.com/calf-studio-gear/calf.git /tmp/calf-src
cd /tmp/calf-src && cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
    -DWANT_GUI=OFF -DWANT_JACK=OFF -DWANT_LV2=OFF -DWANT_LV2_GUI=OFF \
    -DWANT_SORDI=OFF -DBUILD_SHARED_LIBS=OFF -DCMAKE_CXX_FLAGS=-I/tmp/calf-stub \
  && make -C build -j2

# 2) the run
sh tools/lsp/build_race.sh && ./build/mixg_race
```

## Pitfalls when connecting third-party DSP (hit in practice)

1. **LSP**: `set_*()` **do not apply** settings until `update_settings()` is called.
   Without it the curve is zero → output 0.
2. **LSP**: `dspu::Equalizer::init(nFilters, firRank, convolver)` — firRank
   is mandatory even for IIR mode (we take 12, as in their plugin).
3. **LSP**: the library must be linked **statically** (`.a`): in a `.so` the
   dsp-lib pointers are local to each unit, `dsp::init()` from the program does not fill them.
4. **Calf**: **`params_changed()` strictly BEFORE `activate()`**. `activate()`
   itself runs `process()` for reset, and with `attack = -1` (default) it gives NaN
   stuck in `linSlope`.
5. **Calf**: `mix` and `makeup` are **linear multipliers** (1.0 = “normal”,
   0 = silence/bypass). `knee` is **squared** inside `sqrt()`; knee = 0
   gives `linKneeStart = inf` → NaN. Their benchmark default: `knee = 40000`.
6. **Calf**: `set_sample_rate()` is the only way to set `srate`
   (direct field assignment does not work).
