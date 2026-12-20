# MIX.G — lessons: how to build a stable audio engine

[English](LESSONS.en.md) | [Русский](LESSONS.md)

**What this is.** A practical digest from the development of MIX.G (a headless live mixer:
PipeWire + CLAP + native DSP + web UI). Not “how it is designed”, but **what actually
breaks**, why, and which rule catches it. A file for those who start the
architecture again: take the principles, the pitfalls have already been verified on hardware (XR18,
48 kHz, buffer 64, 30-minute runs of 182 slots).

Sections:
1. RT principles (what the hot path does not do)
2. Concurrency — the most expensive bugs
3. CLAP hosting
4. Graph / plan / rebuild
5. Sidechain
6. Spectrum / RTA
7. UI — where memory and DOM bugs hide
8. Bench and “stable” criteria
9. Checklist before believing “it works”

---

## 1. RT path principles

The hot path (`rtCallback` / `process`) is exactly this:

```
input → DSP along the ready plan → output
```

**Forbidden in RT:** malloc/free, mutexes, syscalls (except transport read/write),
logging, `std::string`, exceptions, `dlopen`, taking a new lock,
`std::function` with allocation.

**Allowed:** atomics (`relaxed`/`release`/`acquire`), writes into pre-allocated
buffers, a branch on an atomic flag, a meter `store`.

**Buffer rule:** everything the loop needs is allocated at **plan build time**
(control thread) and lives in `Plan`. RT only reads/writes.

**Meter rule:** RT writes `atomic<float>` (`store relaxed`), the UI reads
(`load relaxed`). No callbacks, no locks.

---

## 2. Concurrency — that is where most time burns

### 2.1. Plan publication
- One `atomic<Plan*> live_`. RT does `live_.load(acquire)` every block.
- Control builds `next` **outside the lock**, then under `pubMtx_`:
  `old = live_.exchange(next)`, the old one goes to deferred free
  (grace period ≥ a few blocks, so RT is guaranteed to have stopped touching it).
- **Never** mutate a `Plan` while RT can still execute it.

### 2.2. A non-atomic `int` is a race (SO much time lost)
Real case: `int tapSlot` (in `StripNodeState`) was written from control and read
from RT. RT **cached the old value** — the mutation “did not arrive”, the spectrum
froze. No crashes, just an invisible “stuck” state.
**Rule:** any scalar that control writes and RT reads is `std::atomic`.
Even “just one int”. The compiler and CPU will win the race against you, and you will spend a week
looking for the bug in the DSP.

### 2.3. Shared access to someone else's plan
Real case: `setSpectrumTap()` (from the HTTP thread) wrote `tapSlot` into the
`live_` plan **without `pubMtx_`**, racing with `controlLoop`, which at that moment
was publishing a new plan. The write went into the **old** plan, RT executed the new one.
**Rule:** any mutation of “the current live” state goes under the same lock
that publishes it. The `pubMtx_` lock serializes “compiler ↔ control”.

### 2.4. Idempotency “set and do not break”
Real case: `setSpectrumTap` on a **repeat** request for the same source first
**removed** the old tap (`tapSlot=-1`), then did an early return “no change”. Result: it removed its own tap and did not put it back. The UI polled at 15 Hz →
the spectrum froze.
**Rule:** the check “is this the same? → return” must come **before** any
side effects (removing the old one, `clear()`). Order: *first decide whether to
change; then change*.

### 2.5. Double buffering for snapshots (spectrum, meters)
A snapshot = two buffers + `atomic<int> active`. The writer fills the “inactive” one,
then `active.store(next, release)`. The reader: `cur=active.load(acquire)`,
copies `snap[cur]`. Thus the UI never sees a half-written frame and never
blocks RT.

### 2.6. The rule “anything that captures state on every tick”
If a function is called ~15 times a second from the UI and at the same time **mutates**
shared state — check that on “nothing changed” it **touches nothing**. Otherwise you
get flicker/sticking.

---

## 3. CLAP hosting

### 3.1. `clap_entry->init()` — exactly ONCE per library (the main lesson)
LSP is **one `.so` for 184 plugins**. If you do `dlopen + init` for every
instance and `deinit + dlclose` on destroy — the **second+ instance gets
`nullptr` factory** (`no plugin factory`). The scanner on every `/api/plugins`
also did init/deinit of the library — **breaking already playing plugins**.
**Solution:** a `SharedLibrary` registry by path (refcount):
- first `acquire` → `dlopen + init`;
- last `release` → `deinit + dlclose`;
- instances hold `shared_ptr<SharedLibrary>`, the scanner takes from the same
  registry (does NOT do its own dlopen/init).

### 3.2. Check the plugin before the real load
`add_plugin` first creates a “trial” state and destroys it — otherwise a plugin that
definitely will not come up gets into the slot.

### 3.3. `create_plugin` may return null with a valid id
Different builds/chains of LSP: in some the `id` from the descriptor is creatable, in others
`create_plugin` refuses (“Invalid identifier”). Do not trust “id from descriptor = id for create”
blindly: wrap in try and show the plugin's real error, not “unknown type”.

### 3.4. Do not confuse “failed to load” and “not found”
`slot/add` accepts **only native** kernels (`hasKernel`). CLAP goes through
a **separate** `/slot/add_plugin {path,id}`. If the UI sends CLAP to `slot/add` —
you get `unknown kernel type`. Separate the endpoints and validate in the UI.

---

## 4. Graph / plan / rebuild

### 4.1. Plan = an immutable snapshot
`PlanCompiler::compile(model)` creates a new `Plan` from the model (does not mutate
the old one). Publication is atomic (see 2.1). This is the most reliable scheme: no
partially updated graph, no topology races.

### 4.2. Only a structural change triggers a rebuild
Parameters (gain, filter frequency) go **fast-path** (atomics in the live plan,
no rebuild). A rebuild only on a topology change: added a slot,
sidechain, mono↔stereo, repatched. Otherwise a 15 Hz UI would hammer the compiler.

### 4.3. Restore all RT transient state after a rebuild
Real case: a rebuild creates nodes with `tapSlot=-1`, and the control state
“tap enabled” was lost → the spectrum died after any slot addition.
**Rule:** after `live_.store(next)`, carry the “control” flags
(tap, bypass intents, etc.) from the saved control state into the new plan.

### 4.4. Design “mono by default, stereo is a property”
- Mono channel: one buffer, `postMono` without pan.
- Stereo: two inputs, `postL/postR`.
- **Pan is a property of the SEND**, not of the channel: into master/bus the channel pan
  applies; into a stereo AUX — the send pan; into a mono AUX — nothing (do not lose −3 dB).
This eliminates the class “why does a mono channel sound quieter in a stereo AUX”.

### 4.5. A stereo source = a pair of inputs
`physInput` + `physInput+1`. In ROUTING show it as “In N+N+1” on two
rows. If an arbitrary right input is needed — put it into a separate field,
do not hardcode `+1`.

---

## 5. Sidechain

- **Domain:** a channel listens to a channel, a bus listens to a bus. This splits the graph into two
  independent DAGs — topological sort is trivial, there is no cross-domain cycle.
- **Self-reference is forbidden** (check in the API before compilation, not in RT).
- **The pair “source ↔ detector” lives in one thread/partition.** A cross-
  partition handoff costs +1 block of latency and breaks sample alignment.
- **Changing the source is structural** (rebuild, the render order changes).
  Changing the detector frequency/Q is fast-path (atomics).
- **The key buffer (`scKey`)** is copied **after** channel processing, before
  the fader multiplication (pre-fader key), with a mono sum (L+R)/2.
- **In the UI** there must be an explicit source choice in the same domain, without self-reference —
  otherwise “I do not see how to enable sidechain” (that is how it was with us: the API existed, the UI did not).

---

## 6. Spectrum / RTA

### 6.1. Separate master and tap analyzers
- `master` — the mono sum of the master output.
- `tap` — the signal **after a specific slot** (this is the equalizer's spectrum).
One analyzer “for everything” does not fit: the EQ graph must show **its own**
channel, not the master.

### 6.2. RT only copies into a ring, FFT is in control
`pushBlock` (RT) writes 64 samples into the ring; `update` (control, ~2 ms) runs
the LSP Analyzer over the **delta** of new samples; `read` (HTTP) takes the last snapshot
via the double buffer. No FFT in RT.

### 6.3. SCALE FLOOR — for real levels
The RTA scale was −90…0 dB, while a live microphone gives −60…−100 dB → the spectrum “is there,
but not visible”. Extend it to **−120…+6** (or adaptively). “No spectrum” often
means “the fill is at the very floor”.

### 6.4. The master has no tapBuf of its own
For an EQ opened on the **master**, request `scope=master`, not
`scope=eq`. Otherwise the request goes to a non-existent master tap → always empty.

### 6.5. Tap buffer and per-slot copy
`tapAfterSlot(slot)` copies the signal into `tapBuf` only if
`slot == s.tapSlot` (atomic). Setting/removing a tap is under `pubMtx_` on the
**current** `live_` plan (see 2.3, 2.4).

---

## 7. UI — where “strange” bugs hide

### 7.1. `setPointerCapture` on draggable elements is a TRAP
Real case: a fader/knob attached `pointermove` to the **captured element itself**
via `setPointerCapture`. With a real mouse the capture **broke** (cursor
left the element / the DOM was redrawn) — the movement stopped after the first
pixel, “the cap sticks”, “the cursor left the cap”.
**Solution:** `pointerdown` → drag state + `pointermove/up/cancel` on
**`window`**, remove on release. A programmatic `el.click()` passes, a mouse does not —
**test with a real mouse** (`Input.dispatchMouseEvent` in CDP).

### 7.2. The drag editor eats click from controls
Real case: `bindEditorDom` attached `pointerdown` to `.block` and unconditionally
started a drag; on `pointerup` it redrew the DOM → the element (checkbox) was replaced
before the `click` event, and the checkbox “did not toggle”.
**Rule:** on the container's `pointerdown` — guard by
`e.target.closest('button,input,select,textarea,canvas,.chk,.knob,.fader')`
→ do not start the gesture. Otherwise the control will not get the click.

### 7.3. Guard selectors must match real classes
`.fader` does not match `.fader-cap`/`.fader-fill-wrap`. Guard `closest('.fader')`
does not fire. Check with selectors against the actual DOM (`[class*=fader]` or
list the exact classes).

### 7.4. A redraw during a gesture = a lost gesture
`refreshState()` replaces `session.strips` with new objects → the DOM is recreated
→ the captured element disappears. Send fader parameters via the API **without**
`render()`; a full redraw only between gestures.

### 7.5. The state → UI mapping must be complete
Real case: `/api/state` returned `stereo`, but `refreshState` did not copy
it into `session.*` → the checkbox was always off, reset after a redraw.
**Rule:** every API field that the UI shows/edits must be in the
mapping; adding a field to the backend — add it to the client too.

### 7.6. Source catalog in `.gitignore`
The `core` rule (for core dumps) matched the `src/core/` directory — files were **never
committed**. Use `/core.[0-9]*` or explicit paths.

---

## 8. Bench and “stable” criteria

- **Hardware:** XR18, 18×18, 48 kHz, buffer 64 (1.33 ms cycle).
- **RT setup:** PREEMPT_RT, `isolcpus`/`nohz_full`, IRQ affinity for audio,
  `governor=performance`, `mlockall`, SCHED_FIFO.
- **PipeWire:** `force-quantum=64`, `quantum-locked`, XR18 `priority.driver`
  maximum. Do NOT set `api.alsa.period-size` (breaks the quantum).
- **Metrics (record all the time):** `avg_proc_us`, `max_proc_us`, `xruns`,
  `dsp_load_pct`, `avg_wake_us`, process RSS/CPU.
- **Baseline on our code:** 30-min soak, 182 slots (CLAP+native, 2 reverbs +
  2 delays): **0 xruns**, proc ~580–640 µs, load ~43–48% with no drift. That is
  the “stable” bar.

### What the runs showed
- CLAP load is **linear** in CPU as you add gradually (one per
  channel 5→15% CPU, no spikes) — the engine is not quadratic.
- “The whole system froze” — it was a **double load run** (load on top of an
  already loaded engine → doubling 182→360+ and parallel rebuilds). Start the
  load once on a clean engine; after a reboot the bench is empty.

---

## 9. Checklist before “it works”

1. **Test with a real mouse, not `el.click()`.** CDP:
   `Input.dispatchMouseEvent` (mousePressed/mouseMoved/mouseReleased).
2. **Read what actually goes to the API** (`/api/state`, `/api/status`,
   Network), not “it should be per the code”. False diagnoses are expensive.
3. **RT scalars are atomics.** Check every shared `int/bool/float`.
4. **Every mutation of the live plan is under `pubMtx_`.**
5. **Idempotent setters:** “same thing → return” BEFORE side effects.
6. **After a rebuild — restore transient flags.**
7. **Meter scales — for real signal levels.**
8. **Warm the bench:** do not start the load twice.
9. **A clean rebuild** when ODR/layout desync is suspected
   (`rm -rf build && cmake ...`), because a `sizeof` change in one
   header with an incomplete incremental build gives “one object — two
   values”.
10. **Write a test for every bug found** (DSP plan test, tap test, stereo pan
    test). With us: `plan_test`, `spectrum_tap_test`, `sidechain_*`,
    `auxfx`, `comp` (stereo symmetry).

---

## 10. For a “different approach”

Whatever you choose, these invariants will almost certainly stay:
- **One RT thread executes an immutable plan** (or an equivalent: a graph
  built in advance, with no allocations in the hot path).
- **Control is separate**, publication is atomic, the old one has a grace period.
- **Everything shared between RT and control is atomic**, and mutations of the live one are under the
  publication lock.
- **A CLAP library is loaded once** (refcounted).
- **UI gestures are on `window`**, not on the captured element.
- **Measure, do not believe:** xruns, proc_us, load, a real mouse, real levels.

If a new approach makes it possible to “not restore transients after a
rebuild” (e.g. state lives outside the plan) — that is a big simplification.
If the plan stays — put item 4.3 into the design right away.
