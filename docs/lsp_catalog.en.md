# LSP: what can be taken — and what is already taken
[English](lsp_catalog.en.md) | [Русский](lsp_catalog.md)

Revision 2026-12-03. An inventory of `lsp-dsp-units` for MIX.G tasks
(including a future UI with metrics and visualization).

## Already ported

| Component | What | Where |
|---|---|---|
| **EQ8 → `dspu::Equalizer` (IIR)** | 8 static bands | `src/dsp/LspDsp.{h,cpp}`, build with `-DMIXG_LSP_DSP=ON` |

Measurement: 24 channels × 8 bands with real gain — **74.8 → 23.9 µs (×3.1)**.
The 9th dynamic band remains ours (LSP does not have it).
Without LSP the engine builds as before (its own biquads).

## What is in LSP and worth taking

### 🔴 High priority — right for the UI and metrics

| Module | What it gives | Why we need it |
|---|---|---|
| `util::Analyzer` | FFT analyzer: `process()`, `get_spectrum()`, `get_frequencies()`, windows, reactivity | **RTA/spectrum on channels and master** — right for the visualization you are talking about |
| `meters::PeakMeter` | peaks, hold, fall | level meters on every channel |
| `meters::TruePeakMeter` | true-peak with 2/3/4/6/8× oversampling | overload indicator (important for live) |
| `meters::LoudnessMeter` | LUFS (ITU-R BS.1770), moments/integral | master loudness meter |
| `meters::Correlometer` | L/R correlation | stereo base |
| `meters::Panometer` | pan | pan indication |
| `util::MeterGraph` / `ScaledMeterGraph` | meter graph caching | FFT graphs for the UI without lag |

### 🟡 Medium priority — FX and master

| Module | What | Where |
|---|---|---|
| `dynamics::Limiter` | a real limiter (our master has a simple clip) | master limiter |
| `dynamics::Expander` | downward/upward expander | gate alternative, de-esser |
| `dynamics::SurgeProtector` | DC/rumble protection | master |
| `filters::Equalizer` (already taken) + `filters::Filter` | single filters | DEQ1, future |
| `util::Convolver` | fast (FFT) convolution | **IR reverb**, cabinet simulator |
| `util::Oversampler` | 2/3/4/6/8× | non-linear effects without aliasing, DEQ1 |
| `util::Crossover`, `LPCrossover`, `FFTCrossover` | multi-band splitting | multiband compressor |
| `util::Sidechain` | a full SC bus (sources, modes, pre-EQ) | SC for compressor/gate — if we want it more complex than ours |
| `util::SpectralProcessor` / `SpectralSplitter` | spectral processing | creative FX |

### 🟢 Low priority / later

`noise::Velvet` (noise generator), `util::Dither` (master dither),
`util::Oscillator`, `sampling::SamplePlayer`, `util::ADSREnvelope`,
`util::LatencyDetector`, `util::ResponseTaker` (frequency response measurement),
`3d::*` (not needed).

## What this means for the UI

Your task “an adequate UI with metrics, spectra and visualization” is almost
entirely covered by **three** modules:

1. **`Analyzer`** — spectrum. Gives a ready array of frequencies/levels for drawing.
2. **`PeakMeter` + `TruePeakMeter`** — levels and overload.
3. **`LoudnessMeter`** — LUFS on the master.

Plus `MeterGraph` — so that FFT lines are not computed on every Canvas frame.

## How to build

```sh
sh tools/lsp/fetch_lsp.sh                 # once: clones and builds
cmake -S . -B build-lsp -DMIXG_LSP_DSP=ON
cmake --build build-lsp -j2
```

Without the `MIXG_LSP_DSP` flag everything builds as before (own biquads, EQ8
is functionally identical but slower).

## Limitations

- **LGPL-3.0**, static linking → when shipping the `.a` you need to
  provide the ability to relink (a standard LGPL requirement).
- `dsp-units` pulls in `libsndfile` and `expat` — already in the system.
- LSP's `dsp::init()` must be called once before the first kernel
  (done in `LspDsp.cpp::ensureInit()`).
