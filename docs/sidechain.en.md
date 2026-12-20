# Sidechain: routing and domains
[English](sidechain.en.md) | [Русский](sidechain.md)

Stage 1 of the “everything in order” plan: **sidechain actually reaches the kernels**.
Before this fix `ScParams` was created empty in `runChain` — `sc.active`
was always `false`, i.e. the sidechain of Gate/Compressor/EQ8 did not work
anywhere, including the UI.

## Model

Sidechain is a **property of the slot**, not of the kernel: any detector kernel
reads it (`gate`, `comp`, the `eq8` dynamic band).

```
SlotModel::scEnabled, scSource, scDomain,
           scKeyMode, scKeyFreq, scKeyQ, scGainDb
```

## Domains

The key and the receiver must be in the **same domain**:

| Domain | Who → whom |
|---|---|
| `kScDomainStrip` | channel → channel |
| `kScDomainBus` | subgroup → subgroup |

Cross-domain edges (channel → bus) are forbidden: they would introduce an
order dependency between render phases. The API answers `400`.

AUX / FX / master have no sidechain.

### Why it is safe

- Strips are executed **before** all buses → the `bus` domain cannot physically
  depend on the `strip` domain.
- Inside each domain there is its own topological sort by sidechain edges
  (`topoBySidechain` in `PlanRouting.cpp`).
- A cycle (including self-reference) is rejected at compile time.

## Phase alignment

The key is taken **after PDC** of the source node:

```
StripRun:  in → [chain] → preL/preR → PDC → preL/preR → scKey = (L+R)/2
                                                        └→ post-fader → main/sends
BusRun:    [chain] → fader/pan → PDC → scKey = (L+R)/2
```

Since PDC already brings all branches to `maxBranch`, the key and the processed
signal live in the same time plane — no separate calibration needed.

Cost: one `scKey` buffer per channel and per bus (0.25 KB at block 64).

## Execution order

`layoutRouting` builds `source → consumer` edges and sorts the domain.
Without sidechains the order does not change (the base `stripOrder`/`busOrder`
stays as is) — this matters for the stability of PDC and the UI.

## API

```
POST /api/slot/sidechain
{
  "ch": 1, "kind": "strip", "slot": 0,
  "enabled": true,
  "source": 0,          // index in the receiver's domain
  "key_mode": 1,        // 0=off, 1=BP, 2=LP, 3=HP
  "key_freq": 250,
  "key_q": 0.7,
  "gain_db": 0
}
```

- `key_mode/freq/q/gain_db` — atomics: applied **without** a rebuild.
- `enabled/source` — structural change → rebuild (render order).

`GET /api/state` returns `slots[].sc` for all entities.

## Tests

`tests/sidechain_routing_test.cpp`:

1. Channel 1 compressor listens to channel 0: quiet key → 0.1768,
   loud → 0.0483 (suppression ×3.7).
2. The receiver comes before the source in the model, but the compiler reorders
   them so the source goes first.
3. A↔B cycle is rejected.
4. A cross-domain key is silently dropped (scBuf = nullptr).

## Live check

```
POST /api/slot/sidechain {"ch":1,...,"source":0,...}  → {"ok":true}
POST ... {"source":99}   → 400 "source out of domain"
POST ... {"source":<self>} → 400 "self sidechain"
```

`xruns 0`, DSP load 0.97 % with an active sidechain.
