# EQ8 dynamic band on LSP (stage 2)
[English](dynband_lsp.en.md) | [Русский](dynband_lsp.md)

Task: remove our scalar dynamics from EQ8 and build it from LSP — for
speed and “proper” GR/sidechain meters.

## Key reconnaissance fact

There is **no** ready-made `DynamicFilter` with sidechain in `lsp-dsp-units`.
`DynamicFilters::process(id, out, in, gain[], n)` accepts an already prepared
gain curve. Dynamics is built from three parts:

```
Sidechain.detect()  →  Compressor.process(gain[], env[], key, n)  →  DynamicFilters.process(id, out, in, gain, n)
```

Implemented as `lsp::DynBand` (`src/dsp/LspDsp.{h,cpp}`).

## Measurement

Scenario: bell 2 kHz +6 dB, threshold −30 dB, ratio 4, range 18 dB, block 64.

| | µs/block |
|---|---|
| our scalar band | 2.9–6.6 |
| LSP band (`DynBand`) | 0.94–1.28 |

**×3–5 faster.** The whole EQ8 (8 static + dynamic) with dynamics enabled —
**4.8–5.1 µs/block**.

## LSP pitfalls (all gave silent errors)

1. **`status_t` is not bool.** `DynamicFilters::init()` returns
   `STATUS_OK = 0`. The check `if (!init())` is inverted: the band silently
   ended up in bypass. Check only `!= STATUS_OK`.
2. **`nSlope == 0` = bypass.** `DynamicFilters::process` copies the input
   if `nSlope == 0`. For a bell, `nSlope` is the **number of cascades**, not the slope.
   We set 1.
3. **`knee` is a ratio 0..1, not dB.** `fKnee = 0` → `start = thr*0 = 0`,
   `log(0) = −inf` → `gain = NaN` from the first block. We use 1.0
   (no knee); for a soft knee we convert dB → `exp(-hw)`.
4. **`gain` in `DynamicFilters` is the absolute band gain**,
   `fg = exp(ln(gain)/slope)`. Our semantics is a *correction* to the static
   gain, so we pass `staticGain * VCA`.
5. **`Sidechain` in 2-channel mode requires `in[1]`** for AMAX/SIDE.
   For a mono key a separate instance with `init(1, …)` is needed — otherwise
   garbage is read and suppression “sticks” at −range.
6. `set_threshold(a, r)`: the second argument is the **relative threshold** (0..1],
   not dB.

## Semantics

| EQ8 parameter | In LSP |
|---|---|
| dyn freq/gain/q | `filter_params_t` (fGain — **linear**) |
| dyn threshold | `set_threshold(10^(t/20), 1.0)` |
| dyn ratio | `set_ratio()` |
| dyn attack/release | `set_timings()` |
| dyn hold | `set_hold()` |
| dyn range | suppression ceiling in `gain[]` (`floorGain`) |
| sidechain | `ScParams::buffer` → `Sidechain` (1 channel) |

## Enabling

The LSP path is active only when `dEnabled != 0`. Without dynamics we compute the static
band shift ourselves — there is no point in keeping three LSP objects and four buffers for it.

Rollback: if `MIXG_HAVE_LSP_DSP` is not defined, `DynBand` is a stub and EQ8
works on its own scalar dynamics (behaviour unchanged).

## Tests

`tests/dynband_test.cpp`:

| Scenario | Expected | Actual |
|---|---|---|
| quiet signal (−60 dB) | GR ≈ 0 | 0.00 |
| loud signal | suppression ≤ range | −16.31 (range 18) |
| quiet key | no suppression | 0.00 |
| loud key | suppression | −18.00 |
| complete silence | no NaN | ok |

Test suite: **21/21** (LSP build), **20/20** (regular build).

## What remains outside the scope

- The dynamic band is still **bell**-type; choosing the type
  (`shelf`/`HP`/`LP`) is the next step, `DynamicFilters` can do it
  (`FLT_BT_*`), only `dType` needs to be passed through.
- The detector mode (peak/RMS) and `Sidechain` reactivity are not exposed
  from the UI — currently fixed.
