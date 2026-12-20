# RT cycle profile and optimizations
[English](profiling.en.md) | [Русский](profiling.md)

Revision 2026-12-03. Tool: `tests/prof.cpp` → `./build/mixg_prof`.

## Why

`mixg_bench` gave a single number (111 µs), while `tests/prof.cpp` splits the block into
stages and by plugin types. The risk of aiming at the wrong thing is high: intuition says “EQ
is expensive”, and the measurement showed the opposite.

## Breakdown (24 channels, block 64, budget 1333 µs)

First measurement — 24 instances of each type separately:

| Component | µs | % of budget |
|---|---|---|
| routing + summing (56 channels) | 15.5 | 1.2% |
| EQ8 (24) | 10.4 | 0.8% |
| Gate (24) | 9.7 | 0.7% |
| **Compressor (24)** | **67.3** | **5.1%** |

The compressor is 6.5× more expensive than EQ8 and alone more than all the rest of the work.
The cause is in the code: `log`/`exp`/`pow` **per sample above threshold**, and `log10`
**per such sample** for the GR meter.

## What was done

1. **GR meter — once per block, not per sample** (`Compressor.cpp`):
   accumulate the minimum coefficient `minG` over the block, compute `log10` once.
   `pow(log)` in the curve remains — it cannot be removed without losing accuracy.
2. **Fast path “whole block below threshold”**: one `fabs/max` pass over the block;
   if the peak ≤ threshold — ballistics without the curve, `GR = 1`, `log`/`exp` are
   not called at all. This is the main win on live material (pauses, quiet
   instruments).
   - Limitation: only without sidechain, because the key filter has
     state that cannot be “rolled back on a trial” (otherwise the filter history
     is overwritten). A valid compromise: SC is a minority of instances.

### Result

| Metric | Before | After |
|---|---|---|
| Compressor × 24 (block 64) | 67.3 µs | **46.7 µs** (−31%) |
| Full plan 24×(eq+gate+comp), 10 bus, 10 aux, 2 fx | **111.4 µs** | **81.9 µs** (−26%) |
| Budget load | 8.36% | **6.14%** |

Tests: `mixg_comp_test` is extended with two checks — fast-path transparency
(`maxErr = 0` on a quiet block) and the “quiet → loud” transition (compression
does not turn off).

## A bug found during measurement

In `tests/comp_test.cpp` `runBlocks` read the result from `L`, while the compressor
applied the gain to `R`. All tests looked at the uncompressed channel and passed
**by coincidence**. Fixed: now the kernel processes `L` and the test checks it
(`maxErr = 0`, `makeup: delta 0.24 dB`). If anywhere in the UI or
meters the result was read from `R`, it is worth checking.

## What is next, by decreasing gain

1. **LSP batch for EQ8** — ×4.2 for 24×8 bands: frees ~6% of the budget.
   Pitfalls and numbers — `tools/lsp/README.md`.
2. **Fast path for sidechain compressors** — if the key filter is not needed
   (`keyMode == 0`), the state has no history, and the path is applicable without caveats.
3. **Gate** (10 µs) — probably the same nature (envelope + `log`), worth
   profiling separately.
4. **Routing/summing** (15.5 µs) — already cheap, touch last.
