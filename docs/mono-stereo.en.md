# MIX.G — mono/stereo architecture (draft)
[English](mono-stereo.en.md) | [Русский](mono-stereo.md)

Revision 2025-12-04. Branch `feature/mono-stereo-channels`.

## Rule

**Pan is a property of the SEND, not of the channel.**

| Destination | How the signal goes |
|---|---|
| Stereo (master, stereo bus, stereo AUX) | `mono × panL`, `mono × panR` |
| Mono (mono bus, mono AUX) | `mono × 1` (no 3 dB loss) |

The source (channel) always outputs **mono after the fader** (`postMono[]`).
A stereo channel outputs `postL[]`, `postR[]` (already stereo, pan not needed).

## Model

### Channel (`StripModel`)
```
stereo      (0 = mono by default, 1 = stereo)
physInput   — L input (or the only input in mono)
link        (0 = stereo as a property: physInput and physInput+1)
            (1 = linked with a partner channel: odd+even)
```
- **Mono**: `postMono[]` = chain → fader.
- **Stereo**: two inputs → chain (linked) → fader → `postL/postR`.

### AUX (`AuxModel`)
```
stereo      (0 = mono by default, 1 = stereo)
```
- **Mono**: one buffer `auxMono[]`, pan not applied.
- **Stereo**: `auxL[]`, `auxR[]`, pan (balance) applied after the chain.

### Bus / Master
Always stereo (as now).

## Channel stereo linking

Two ways:

1. **Property** — `stereo = 1` on the channel, the second input is taken as
   `physInput + 1`. Convenient when the pair comes from adjacent inputs.
2. **Linking** — channels N and N+1 (odd and even) become one
   stereo pair: parameters, fader, mute, pan are shared.

For the first stage we do the **property** (`stereo = 1`). Linking — the next
step, if needed.

## DSP kernel (mono)

The kernel currently has the signature:

```cpp
void process(void* state, float* L, float* R, PFrames n, const ScParams& sc);
```

**Mono mode**: `R[i] = L[i]` before the call, `L == R` inside. This does **not** change
the math (kernels already saw identical channels), but allows:

1. skipping the second pass in `eq8` (it has two `Equalizer`s);
2. not computing the detector twice;
3. most importantly — no “forgot R” bugs.

It is more correct to add to `KernelDesc`:
```cpp
bool (*processMono)(void* state, float* buf, PFrames n, const ScParams& sc);
// nullptr = the kernel does not support mono → call process(buf, buf, ...)
```

`processMono` is written by the kernel and processes one buffer. For `eq8` this is
one `Equalizer` instead of two.

## What it gives

| | Now | After |
|---|---|---|
| Channel (8 slots, stereo path) | 100% | 50% |
| Mono AUX | stereo path | 50% |
| “L/R divergence” bugs | possible | impossible in mono |

## Tests

1. `auxfx`: mono AUX — `0.5 × 1.0` (not 0.5×0.707).
2. New `mono_test`: mono AUX and stereo AUX, channel pan,
   master stereo, no L/R divergence.
3. Stereo channel: the same expectations as now.
