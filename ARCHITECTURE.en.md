// MIX.G — architecture decision.
// Headless live mixer: pure ALSA, web control, native DSP + CLAP host.
// Project license: GPL-3.0-or-later (see LICENSE and NOTICE).

# MIX.G — architecture

[English](ARCHITECTURE.en.md) | [Русский](ARCHITECTURE.md)

**Document status:** v0.1 (M1+M2 implemented).
**Goals:** minimal round-trip latency, deterministic RT pipeline, resilience to failures.
**Stack:** C++17, ALSA (no JUCE), cpp-httplib + nlohmann/json, SPSC lock-free queues.

---

## 1. Principles

1. **Data and control are separated.** The RT thread knows nothing about HTTP/JSON; it executes ready-made plans.
2. **Not a single blocking primitive in RT.** No mutexes, allocations, syscalls (except `snd_pcm_*`) or logging.
3. **Control is a compiler.** Any structural change (add channel, slot, repatch) creates a new `Plan` and publishes it atomically. RT sees the new version on a block boundary.
4. **Latency = only what is physically necessary.** No extra memcpys and intermediate buffers on the hot path.
5. **Nothing is lost.** A device/plugin failure leads to predictable degradation (silence/bypass/restart).

---

## 2. Thread map

```
 Browser(s)
    │ HTTP/WS (not RT)
    ▼
 ┌──────────────────────────┐        ┌────────────────────────────┐
 │ CONTROL                  │ Plan   │ RT THREAD (SCHED_FIFO 80)   │
 │  • HTTP: Api.cpp         │ ─────▶ │  pcm_wait → readn           │
 │  • Session (model)       │ atomic │  Plan::run (lock-free)      │
 │  • PlanCompiler          │ ◀───── │  writen                     │
 │  • ctrl-loop (2 ms)      │  Plan* │                             │
 └──────────────────────────┘        └────────────────────────────┘
```

| Thread | Priority | What it does |
|---|---|---|
| `rt` | SCHED_FIFO 80 | `pcm_wait` → read inputs → `Plan::run` → write |
| `ctrl` | SCHED_OTHER | watches `dirty_`, compiles and publishes a new `Plan` |
| `http` | SCHED_OTHER | cpp-httplib, one worker pool |
| `main` | — | entry point, `signal()` |

---

## 3. ALSA layer (`src/alsa/AlsaEngine`)

Our own thin layer over pure ALSA (model — `zita-alsa-pcmi`):

- **Parameters:** `rate`, `period` (frames per block), `periods` (3 by default), `inCh`, `outCh`.
  Latency = `periods × period / rate` = **3×64/48000 ≈ 4 ms**.
- **Format:** `SND_PCM_FORMAT_FLOAT_LE`, `SND_PCM_ACCESS_RW_NONINTERLEAVED` — direct `float*` without conversion on the hot path. On mismatch the device converts in `plughw`.
- **XRun policy:** `snd_pcm_readn`/`snd_pcm_writen` → on error `snd_pcm_recover`, `xruns` counter.
- **The same thread** holds `capt_` and `play_` — no extra threads in the RT path.
- **Capture device may be absent** (e.g. `null` for development) — the engine still works, feeding silence on input.
- **`sync`:** `snd_pcm_link`/shared clock — an option for full-duplex; not enabled in the current version (devices may differ).
- **`enumerateDevices()`** — for `/api/devices`.

---

## 4. Plan: the execution unit (`src/plan/Plan.*`)

```cpp
struct Plan {
    uint64_t revision;
    int sampleRate, period, maxFrames;
    std::vector<StripNodeState> strips;   // everything allocated in advance
    std::vector<int>            stripOrder;
    std::vector<BusNodeState>   buses;
    std::vector<int>            busOrder;
    std::vector<OutputNodeState> outs;
    float *masterL, *masterR;
    int   run(const float* const* in, int numIn, float* const* out, int numOut, int frames) noexcept;
};
```

`Plan::run` is the single RT call per block:

1. **memset** outputs and the master bus;
2. for each strip **in `stripOrder`**:
   - input (optional delay, ring), `trim`, **insert chain** (`n.desc->process`),
   - **fader/pan with a linear ramp between blocks** (`curGainL/R`),
   - PDC line, sum into master;
3. buses (stub, sum into master);
4. master: gain + soft clip;
5. **output matrix**: master L, master R, buses → physical outputs.

**Guarantees:** no allocations, no mutexes, only `memset`/`memcpy`/arithmetic.

---

## 5. Plan compiler (`src/plan/PlanCompiler.cpp`)

- Reads `EngineModel` **on the control side**.
- Allocates all buffers (per-strip pre/post, PDC lines, delay lines, kernel state).
- Creates native kernels (`gate`, `eq8`) by `SlotModel::type`.
- Returns `std::unique_ptr<Plan>` or an error.

**Native kernels come from the `kNative` registry:**
```cpp
{ "gate", &dsp::gateDesc }, { "eq8", &dsp::eq8Desc }
```

---

## 6. Publication and lifecycle (`src/control/Session.cpp`)

```cpp
std::atomic<Plan*> live_;       // RT reads with acquire
std::shared_ptr<Plan> published_;

// ctrl:
auto next = compiler_.compile(model_, live_.load(), &err);
live_.store(next.release(), release);

// RT:
Plan* p = live_.load(acquire);
p->run(...);
```

- **The old plan** lives until the next `recompile()`: the RT thread is guaranteed to have finished the current block before ctrl saw `dirty_` (2 ms tick > two 64-sample blocks = 1.3 ms).
- **`emit_`** — atomic “publish the plan” flag: ensures the plan is already compiled when the engine starts, and that RT immediately outputs silence on stop.

---

## 7. Model (`src/plan/Model.h`)

The whole model is `std::atomic` fields (fader, pan, mute, slot type), from which:

- **fast parameters** (fader, pan, trim, mute — strip/bus/master) are written by `Session::trySetStripParam()` directly into the atomics of the **published plan** (`control/FastPath.h`) and simultaneously into the model (the truth for future rebuilds). No rebuild is triggered; RT sees the value on the period boundary. `revision` does not change;
- **structural** (add/remove strip/slot, routing) — `bumpRevision()` + `requestRecompile()`.

Model arrays are `ModelArray<T,N>` (`src/plan/ModelArray.h`), not `std::array`: aggregates with `std::atomic` have no implicit default constructor, and `std::array` does not initialize them (verified: under optimization the elements got garbage). Plan node arrays are `PlanArray<T>` (`src/plan/PlanArray.h`) for the same reason (plus plan nodes are not movable, and `std::vector` requires movability for `resize`).

---

## 8. DSP kernels (`src/dsp/Kernel.h`)

Descriptor model (model — `omx-dsp`):

```cpp
struct KernelDesc {
    const char* type;
    const ParamDesc* params;  uint16_t n_params;
    const MeterDesc* meters;  uint16_t n_meters;
    uint32_t state_bytes;
    bool (*init)(void* st, int sr);
    void (*reset)(void* st);
    void (*set)(void* st, const float* values, bool bypass);
    void (*process)(void* st, float* L, float* R, PFrames n, const ScParams& sc);
    int  (*latency)(const void* st);
    float (*meter)(const void* st, int idx);
};
```

- The **plan** allocates the state; the kernel only initializes and processes.
- **No virtuality per sample**, one call per block.
- Implemented `gate` (threshold, range, envelope, hold, zone, hysteresis, sidechain filter) and `eq8` (8 bands, RBJ, HP/LP with order).

---

## 9. HTTP API (`src/net/Api.cpp`)

| Method | Endpoint | What it does |
|---|---|---|
| GET  | `/api/status` | running, device, period, xrun, dsp-load, plan revision |
| GET  | `/api/devices` | list of ALSA PCMs |
| GET  | `/api/state` | strips, buses, slots, routes |
| POST | `/api/engine/start` | open PCM, compile plan, start RT |
| POST | `/api/engine/stop` | silence → stop |
| POST | `/api/strip/add` | new channel |
| POST | `/api/strip/remove` | remove channel |
| POST | `/api/slot/add` | insert a native kernel |
| POST | `/api/slot/remove` | remove a slot |
| POST | `/api/param` | fast-path: `{"target":"strip\|bus\|master","ch":N,"param":"faderDb","value":-6}` |

**Rule:** the HTTP thread **never** writes into RT. Only through model → `touch()` → ctrl → new `Plan`.

---

## 10. UI (`web/`)

Reference — `ui-reference-approved.html`:

- **Theme tokens:** `:root` — `--bg/--panel/--txt/--danger/--ok/--warn`, accents `--a1..--a8`.
- **Strip:** pan knob → SOLO → clip LED → `[meter | scale | fader]` → MUTE → name display.
- **Elements:** knob (72–92 px, canvas), fader (track slot, fill, round cap), slider, buttons, toggles, checkboxes, select, meters.
- **Meter:** −60…+10 dB, green ≤ −6, yellow ≤ 0, red up to +10.
- **Style:** dark three-dimensional “hardware” (gradients, inset shadows, colored LEDs).

---

## 11. Roadmap

| Stage | Content | Status |
|---|---|---|
| **M1** ALSA | `AlsaEngine` (period 64, float, xrun), `main`, `/api/status` | ✅ |
| **M2** Plan | `Plan` + `PlanCompiler`, ctrl thread, atomic publication | ✅ |
| **M3** DSP | `KernelDesc` + `gate`/`eq8`; fader/pan/trim in the strip | ✅ (base) |
| **M4** Web | REST + UI (strips, faders, meters), state | 🔄 |
| **M5** CLAP | `PluginBridge`, scan, insert into a slot, state/params/meters/plots | ✅ |
| **M6** Stability | external modules (`.so` ABI), PDC, solo, sidechain | ✅ |
| **M7** LV2/VST3 | via the same `PluginBackend` | ⏳ (planned) |

---

## 12. Performance (measured)

| Configuration | µs/block | Budget 64 @ 48k | Load |
|---|---|---|---|
| 16 strips × 2 slots | 14.4 | 1333 µs | **1.1 %** |
| 64 strips × 8 slots | 352 | 1333 µs | **26.4 %** |

Budget = `period / sampleRate`; test: `./build/mixg_bench [strips] [slots] [period]`.
In the benchmark slots cycle: `eq8` → `gate` → `comp` (each kernel is a third of the slots).
Measurements: `eq8+gate` 205 µs (15.4 %), `eq8+gate+comp` 352 µs (26.4 %).

---

The `EQ8` kernel is synchronized with `livemixer`:
8 static bands (RBJ: peak/shelf/HP/LP/notch/all-pass, HP/LP with orders 12/18/24 dB/oct) and a 9th **dynamic band** (band-pass with gain=0, parallel band-gain, attack → hold → release envelope, threshold/ratio/range, sidechain BP/LP/HP). Parameters — 59, ids compatible with the livemixer UI (0..47 bands, 48..58 dynamics).

The `Gate` kernel: two-slope hysteresis, soft zone in the log domain, hold, sidechain key filter; meters GR / envelope / open.

The `Comp` kernel: threshold, ratio, attack/release, makeup, **soft-knee (quadratic curve)** and peak hold; sidechain filter; meters GR / envelope; table log2 (4096 points) for the envelope.

---

## 13. Known limitations of the current version

1. ~~Fader via rebuild~~ — **done**: parameters are written into the plan atomics (`control/FastPath.h`).
2. ~~PDC stub~~ — **done**: `PlanPdc.cpp` computes delays of **all** branches and pads short ones with rings. The `delay` kernel gives exact latency via `KernelDesc::latency` right after `set` (not only after the first `process`).
3. ~~Buses have no inputs~~ — **done**: sends (pre/post), groups, bus hierarchy (`PlanRouting.cpp`). Bus order is topological (children before parents), loops in the graph are rejected with a compile error.
4. ~~CLAP~~ — **done** (hosting, not plugins): scanning, loading, parameters, state, latency. LV2/VST3 — via the same `KernelDesc` contract.
5. **Web UI** — currently static + API, without live meters via WS (WS — M4).
6. **Both devices must be set separately** (`--in`, `--out`): a device may be `null` for development.

### CLAP hosting (`src/clap/`)

- `Scanner` — finds `.clap` in `$CLAP_PATH`, `~/.clap`, `/usr/lib/clap`.
  Scanning loads the library, reads descriptors and **unloads** it.
- `PluginBridge` — `clap::Instance`: loading, activation, parameters, state, latency.
  Implements `clap_host_t` and the `params`, `latency`, `log` extensions.
- `ClapKernel` — **one** `KernelDesc` for all plugins. Adding a plugin does not
  require a new kernel type: the descriptor takes `Instance` from its `State`.
- Slot type: `clap:<path>:<plugin-id>`. Parameters are not in the `Plan` snapshot (their
  count is dynamic) — the control thread makes a `float[]` snapshot.
- Parameter events — via `SpscQueue` (control → RT), lock-free.
- `freeKernelState` knows about two kinds of state (raw aligned buffer
  and `new State` for CLAP) — otherwise ASan catches `new-delete-type-mismatch`.

### Solo (`plan/Solo.h`)

- Solo is **attenuation**, not a switch-off: non-soloed get `solo_mute_db`
  (default −12 dB, like `solo-mute-gain` in Ardour). The answer to “why not silence” comes
  from a live concert: you still see the other sources.
- A `soloCount` counter, not a flag: two solos do not cancel each other.
- Priority: **explicit mute wins over solo** (mute × soloAttn).
- Both strips and buses are attenuated; soloing a bus does not solo its contents
  (traditional consoles; in Ardour — the same without solo-isolate).
- Toggling solo is **fast-path**: the plan is not rebuilt, `revision` does not change.
  The attenuation level changes via `/api/param` `{"target":"master","param":"soloMuteDb"}`.

### Routing and sends

- A strip's **main** goes to EXACTLY one point: master (`groupAssign = -1`) or
  a group input (`groupAssign = b`). This also determines which branch PDC is spent on.
- **Sends** (`sends[b]`, `sendPre[b]`) — additional branches of the same point.
  A pre-send takes the signal before fader/mute; a post-send — after.
  “Off” is the level `kSendOffDb` (-200 dB); zero = unity.
- **Bus hierarchy**: `BusModel::outTarget`: `0` = master, `b+1` = bus `b`.
  The parent is counted taking the full depth of children into account — PDC aligns both branches.
- **Centres**: any change of send/group changes the topology → `requestRecompile()`
  (unlike faders, which go fast-path). The send level can be changed
  without a rebuild (atomic), but adding a new send is a rebuild.

### Kernel contract rules (learned the hard way)

- `KernelDesc` is a **positional** struct. `destroy` is the **last** field;
  inserting it in the middle shifts `set`/`process` and gives silent
  wrong behaviour (e.g. `destroy` calling `reset`).
- If `init` allocates memory (like `delay` — delay rings), `destroy` **must**
  free it. `freeKernelState(desc, state)` is the only correct way.
- `latency()` must return the exact value **right after `set`**, otherwise PDC
  in the plan compiler will compute zero and the branches will drift out of phase.
- Slot parameters live in `SlotModel::values[]` (with `valueCount`) and are applied in
  `fillChain` before `latencySamples` is taken.

---

## 14. Repository layout

```
MIX.G/
├── CMakeLists.txt
├── extern/
│   ├── cpp-httplib/
│   └── json/                       # nlohmann/json (single_include)
├── src/
│   ├── main.cpp
│   ├── core/
│   │   ├── Types.h                # constants and aliases
│   │   ├── SpcQueue.h             # lock-free SPSC
│   │   └── Dsp.h                  # db/lin, ramp, mix, denormals
│   ├── alsa/
│   │   ├── AlsaEngine.h
│   │   └── AlsaEngine.cpp
│   ├── dsp/
│   │   ├── Kernel.h               # descriptor
│   │   ├── Gate.h  / Gate.cpp
│   │   └── EQ8.h   / EQ8.cpp
│   ├── plan/
│   │   ├── Model.h
│   │   ├── Plan.h  / Plan.cpp
│   │   ├── PlanCompiler.h / PlanCompiler.cpp
│   ├── control/
│   │   ├── Session.h / Session.cpp
│   └── net/
│       ├── Api.h / Api.cpp
├── web/                           # static (UI)
├── tests/
│   ├── bench.cpp
│   └── alsa_probe.c
└── systemd/                       # unit (TODO)
```

---

## 15. How “the best for minimal latency” works

1. **Period 64 × 3** → 4 ms buffer; the device holds 32/64 without xruns under PREEMPT_RT.
2. **A single RT thread** — no inter-thread scheduling in the hot path.
3. **The plan is linearized** — `run()` walks the `stripOrder` array, no `switch`, no `dynamic_cast`.
4. **`float*` without conversion** (RW_NONINTERLEAVED + FLOAT_LE), zero extra memcpys.
5. **Native kernels via a function pointer per block**, no vtables per sample.
6. **Publish-only structural changes**, fast-path for parameters.
7. **Denormals/FTZ** on the thread, `-fno-rtti -fno-exceptions` for the RT target.
