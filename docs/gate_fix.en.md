# Gate: state analysis and a fixed bug (2026-12-03)
[English](gate_fix.en.md) | [Русский](gate_fix.md)

Checking “how the gate works” on a live build revealed two defects in
`src/dsp/Gate.cpp`, because of which **the gate in the default configuration never
closed**. Both are fixed, a regression test is added.

![EDIT screen, slot 1 (gate)](shots/gate_slot1.png)

## What is visible in the UI

The GATE panel shows: a transfer graph (threshold −30, zone/hysteresis),
IN and GR bars, six knobs (RANGE, ATTACK, HOLD, RELEASE, ZONE, HYST),
a `NATIVE` badge and a live `GR −96.0 dB` indicator.

The UI itself worked; the error was in the DSP kernel.

## Bug 1 — a degenerate curve at `zone = 0`

The zone/hysteresis thresholds were computed as:

```
zoneStart = thr*(1-zone)   zoneEnd = thr
```

At `zone = 0` we get `zoneStart == zoneEnd == thr`. In `zoneGain()` there was:

```cpp
if (x >= x1) return 1.f;
if (x <= x0) return rangeLin;
```

and with `x0 == x1` the degenerate interval always hit the first branch →
**gain = 1 on any signal**. The gate is “open” regardless of level.

**Fix:** a degenerate interval is recognized by an explicit `isStep` flag
(tolerance 1e-4) and treated as a strict step: below threshold — RANGE,
at/above — 1.

## Bug 2 — the smoothing coefficient did not account for the block length

`refreshDerived()` computes:

```
relCoef = exp(-1 / (releaseMs * 0.001 * sr))
```

This is a coefficient **per sample**, but it was applied **once per block**:

```cpp
g.env = relCoef * g.env + (1 - relCoef) * blockPeak;
```

At block 512 “release 120 ms” is actually stretched 512 times: over
40 quiet blocks (≈0.4 s) `env` fell by only ~3 %, and the envelope “stuck”
at the loud signal level. The gate stayed open.

**Fix:** the coefficient is recomputed for the block length:

```cpp
const float relCoef = std::exp(n * std::log(g.relCoef));
const float atkCoef = std::exp(n * std::log(g.atkCoef));
```

## Check

`tools/gate_zone_repro.cpp` — a minimal repro on default settings
(loud → quiet). Before the fix: `BUG — gate did not close`. After:

```
block 19 amp 0.500  env   -6.0 dB  open 1  GR   0.0 dB
block 30 amp 0.001  env  -52.3 dB  open 0  GR -60.0 dB
block 59 amp 0.001  env  -60.0 dB  open 0  GR -60.0 dB
RESULT: OK — gate closed
```

Regression test #6 in `tests/gate_test.cpp` pins the scenario.
Full suite: **19/19 tests pass**.

## Measuring gate movement through the UI

The web interface reaches slot parameters by double-clicking the
`SLOT 1` tab. The script `tests/gate_shot.py` does this via CDP (chromium with
`--remote-debugging-port=9222`) and captures a PNG.

> `tests/gate_shot.py` creates a tab via `/json/new`. After capture
> **always** `pkill -f 'chromium.*9222'`: a stuck headless browser
> burns CPU and interferes with the RT cycle.

## Live check

On the XR18 bench all `input_peaks` were zero — no signal was fed to the inputs,
so the gate was rightly silent (with `xruns 0` and DSP load 0.76 %).
To see the gate work, a real signal at the input is needed.
