# EQ8 + Dyn1: metrics and spectrum in the UI
[English](eq8_dyn_ui.en.md) | [Русский](eq8_dyn_ui.md)

## What was added

### 1. Dynamic band type (`dyn_type`, id 59)

The dynamic band was always `bell`. Now — `bell / low shelf /
high shelf / high cut / low cut / notch`, like the 8 static bands.

The parameter is added **at the end** of the list (`60` parameters instead of `59`) —
the existing ids `0..58` did not shift, saved sessions still load.

The `kDBell…kDNotch` → `FLT_BT_*` mapping lives in `lsp::dynLspType()`
(`src/dsp/LspDsp.cpp`), so EQ8 does not know LSP constants.

### 2. Master output RTA (`/api/spectrum`)

Backend — `src/core/Spectrum.{h,cpp}` on `lsp::dspu::Analyzer`.

```
RT thread  → pushBlock(mono sum master L/R)   ← only memcpy into the ring
ctrl-loop  → update()                          ← FFT, outside RT
UI         → GET /api/spectrum                 ← 128 points, log grid
```

- Ring for 4 FFT windows; on lag the last window is taken.
- Publication — double buffering + an atomic index (the UI never
  reads a half-written snapshot).
- 128 points, `20 Hz … 20 kHz`, log scale; levels in dB.

**A trap we caught:** `Analyzer` is streaming. If you call `update()`
rarely and feed it the “last window”, it constantly gets
the same thing and the spectrum stays at zero. You must feed the **delta** of new
samples since the last call; `update()` in the control loop every 2 ms ensures this.

### 3. UI

`native-eq8.js`:

- **Spectrum** — blue fill under the frequency response curve (gradient 0…−90 dB).
  Source — `startSpectrum()` from `native-controls.js`, a separate poll
  `/api/spectrum` (≤15 Hz), not tied to the slot meters: RTA is a property of
  the master, it can be shown on several screens.
- **Dynamics type** — selector `Bell / Low Shelf / High Shelf / Low Cut /
  High Cut / Notch` in the “D” band panel.
- A dotted yellow dynamics curve is built for the selected type.

## GR metrics

Already worked: `meterOut[0]` of the EQ8 kernel = GR of the dynamic band, polled via
`/api/slot/meters`. Now GR comes from `DynBand::grDb()`, i.e. from
LSP `Compressor::process` — the reference value relative to the static
band gain.

## Tests

| Test | What it checks |
|---|---|
| `mixg_dynband_test` | 5 DynBand scenarios (quiet/loud/key/silence) |
| `mixg_spectrum_test` | 1 kHz sine → peak at 1004 Hz; silence → −180 dB |
| `mixg_ui_check` | UI modules parse, dialogs are created |

Suites: **21/21** (without LSP) and **22/22** (with LSP).

## Live check

```
GET /api/spectrum
{"bins":128,"low_hz":20,"high_hz":20000,"db":[…]}
```

Without a signal — `−180 dB` at all points (correct: XR18 inputs are empty),
`xruns 0`, DSP load ~1 %.

## Equalizer spectrum (per-channel)

### Requirement

If a channel 2 EQ is open, the graph shows **the channel 2 signal after this
slot**, not the master output. On close — the tap is removed.

### How it is arranged

The strip node now has a “tap”:

```
StripNodeState::tapBuf   — mono buffer (always allocated)
StripNodeState::tapSlot  — after which slot to tap; −1 = off
```

`runChainTapped()` — a copy of `runChain()` that after the `tapSlot` slot
does `tapBuf[i] = (preL[i]+preR[i])*0.5`. Copying happens **only**
when `tapSlot ≥ 0`, i.e. while the equalizer is open in the UI.

The chain works in-place, so the copy is exactly the output of the N-th slot:
previous slots are included, later ones are not.

Edge cases:
- a bypassed slot → the tap is still taken (the unmodified signal is visible);
- `tapSlot` outside the chain → no copying;
- an empty chain but `tapSlot = 0` → the input is given (live spectrum, not silence).

### Two analyzers

`SpectrumAnalyzer` now contains `master()` and `tap()` — independent
`SpectrumTap`s (own ring + own FFT). Otherwise a channel graph would show the
mix.

### API

```
GET /api/spectrum?scope=master
GET /api/spectrum?scope=eq&kind=strip&ch=2&slot=0
POST /api/spectrum/tap {"kind":"strip","ch":2,"slot":0}
POST /api/spectrum/tap {"ch":-1}      → remove the tap
```

`scope=eq` enables the needed tap itself; switching between channels is served
without a plan rebuild.

### UI

`native-eq8.js` requests `startSpectrum(host, cb, 66, {kind, ch, slot})`.
On `card.remove()` it sends `api.spectrumTap(kind, -1, -1)` — RT stops
copying the block.

### Tests

`tests/spectrum_tap_test.cpp`:

| Scenario | Expectation |
|---|---|
| tap off | `tapBuf` empty |
| tap after EQ (+12 dB, 60 Hz) | 0.129 at input 0.071 → **post-EQ** |
| tap on channel 2 | channel 1 untouched |
| `tapSlot` outside the chain | no copying |

`tests/spectrum_test.cpp` additionally: the tap analyzer sees its own
source (400 Hz) independently of the master (1 kHz).

### A note about measurements in tests

A sine must be fed with a **continuous phase** between blocks. If the phase is reset
every block, you get discontinuities and the filter is computed on a different
signal — the measurement stops matching the real one.

## Limitations

- For a bus, the tap is taken after the whole chain, not after a specific
  slot — a simplification: on a bus the equalizer is usually the only one.
  For channels the tap is exact (after the specified slot).
- The RTA loudness scale is fixed (0…−90 dB), no auto-scaling.
- `Sidechain` detector mode (peak/RMS) and reactivity are still
  fixed — not exposed in the UI.
