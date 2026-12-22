# MIX.G

**English** | [Русский](README.md)

**Headless live mixer for a digital console**: a C++17 engine on pure ALSA (no JUCE, no DPF, no mandatory PipeWire layer), a web UI for tablet/mouse, minimal round-trip latency and a deterministic real-time pipeline. One binary — HTTP server + audio engine; the UI opens in a browser.

> ⚠️ **Active development.** APIs, session format, plugin set and UI change without backward compatibility; bugs, unfinished features and regressions are possible. Do not use it on a critical live show without testing it yourself.

> Full architecture — [ARCHITECTURE.en.md](ARCHITECTURE.en.md). Notes on LSP/Calf/Dragonfly — [docs/](docs) and [tools/lsp/README.md](tools/lsp/README.md).

### Screenshots

**MIX** — channel strips, master, side rail (SENDFX/SENDAUX/MUTEGROUP/VIEWGROUP), name chips:

![MIX](docs/shots/mix.png)

**EDIT — EQ8** (slot tabs in subtop, ±24 dB response curve + RTA, cut filter 12/24/36 dB/oct and dynamic band, sidechain, presets):

![EDIT EQ8](docs/shots/edit-eq8.png)

**EDIT — GATE** (native gate: IN meter, THR fader, Levels — IN/OUT peaks up, GR down, Gate transfer graph, GR/SC/OUT meters; Sidechain / Gate / Dry/Wet sections):

![EDIT GATE](docs/shots/edit-gate.png)

**EDIT — COMPRESSOR** (native compressor: IN meter, THR fader, Levels — IN/OUT peaks up and GR down, Compression graph with curve and in/out point, GR/SC/OUT meters; Sidechain / Compressor / Dry/Wet sections):

![EDIT COMPRESSOR](docs/shots/edit-comp.png)

**EDIT — AMP SIM** (Bass.G amp port: Modern/Vintage/Crunch/Hi-Gain/Bass Clean/Vintage/Tube/Fuzz voices, valve select tanh/12AX7/6L6/34/6V6 with matched loudness, Drive/Tone/Dry-Wet; IN/OUT meters):

![EDIT AMP SIM](docs/shots/edit-ampsim.png)

**EDIT — CABINET IR** (IR convolver for cabs/amps — impulse graph, Impulse / Levels / Dry-Wet sections; IN/OUT meters):

![EDIT CABINET IR](docs/shots/edit-cabir.png)


## Features

### Mixer (model)

- **Channels** (mono; a stereo channel = two linked mono inputs, shown as one strip in the UI): input, gate/EQ/dynamics in slots, subgroups, mute groups, input delay (ms/m/ft, 0.1 ms encoder step), fader, pan, solo.
- **Subgroups (buses)** — channel sends, own plugin chain.
- **AUX** (monitors) — physical output only; stereo mode; “matrix mode” (`post_master`) — fed by the master after its chain and sent to physical outputs.
- **FX buses** — sends from channels and subgroups, output to master or a physical output, send to AUX.
- **Master** + discrete **mono master** (M/C: sum, difference or X32-like mode); TP/K/M/S/I/LUFS meters, clip indicator (2 s hold).
- **Send rules**: channel → subgroup/master/physical output, channel → FX/AUX; subgroup → AUX; FX → AUX; AUX → nowhere (physical output only).
- **PDC** (plugin delay compensation), **solo** (including solo-in-place), **sidechain** (including another band/channel), **global TAP/BPM** to sync delays.
- **Universal strip**: one component works as channel / subgroup / FX / AUX / master / send (including `sendFX`/`sendAUX` with independent level and pan).
- **Multichannel file player**: WAV/AIFF/FLAC/OGG → virtual inputs `Player k` (physInput = 1000 + k, up to 32 file channels), transport play/pause/stop/seek/loop, playlists (`~/.config/mixg/playlists/`), the whole playlist is decoded into RAM with streaming start (`decodedFrames`), gapless track switch (`autoPlay`). PLAYER screen (per file channel: volume/MUTE/SOLO, assigned mixer channel name, waveform with progress; long tap/click on the name — assign a mixer channel), playlist track list on the right. **Per-track state is saved individually** for every file in `~/.config/mixg/player/.peaks/<key>.pk` (`MGPK` v3: waveform peaks + channel patch + channel mix `gain/mute/solo`); **SAVE PATCH** button in the transport ("unsaved" indicator); on track change (including gapless auto-advance) the patch and mix are restored automatically. The peaks cache is recomputed if it only holds patch/mix and no peaks.
- **Levels/technical**: block 32…1024 samples (default 64; UI offers 32/48/64/96/128/192/256/512/1024, engine accepts up to 8192), 32-bit float internally, up to 256 input/output channels, XR18 18×18, virtual `snd-aloop` device for a test bench.

### DSP

**Built-in native kernels** (`KernelDesc` contract, `src/dsp`):

| Kernel | Purpose |
|---|---|
| `eq8` | 8 bands (gain ±24 dB) + 9th dynamic band (sidechain, key-filter curve, RTA), HP/LP cut filters 12/24/36 dB/oct, optional `lsp-dsp-units` acceleration (`-DMIXG_LSP_DSP=ON`) |
| `gate`, `comp` | native dynamics kernels with independent attack/release/hold, sidechain, IN/SC/GR/OUT meters and a “peaks” Levels panel (IN/OUT peaks up, GR down), Dry/Wet in dB (replace archived `lspgate`/`lspcomp`) |
| `rcomp` | R_COMPRESSOR: RMS detector with LP/HP input filters, knee (2 branches), pre-comp, auto make-up/release, dry/wet, limiter; UI like `comp` + Detector section |
| `delay`, `delayfx` | delay with sync/divider from the global BPM/TAP |
| `reverb` | algorithmic reverb |
| `gen` | signal generator (sine/noise — for tests) |
| LSP kernels: `lsplimiter`, `lspeq16`, `lspgeq32`, `lspmbcomp`, `lspdeesser` | LSP algorithm ports into our `KernelDesc` (on `lsp-dsp-units` 1.0.40); `lspcomp` and `lspgate` are archived — replaced by native `comp` and `gate` (see `archive/`) |
| Calf kernels: `calfchorus`, `calfphaser` | chorus / phaser |
| Dragonfly kernels: `dfhall`, `dfroom`, `dfearly`, `dfplate` | Dragonfly reverbs |
| `ircab` | cabinet IR convolver (guitar/bass) on `lsp-dsp-units::Convolver`; impulses — `~/.config/mixg/ir/*.wav` (cabinets + amp impulses included; upload your own in the slot), Dry/Wet (mix), IN/OUT meters |
| `ampsim` | guitar/bass amp simulator (AmpBlock port from Bass.G): 8 loudness-matched voices (Modern/Vintage/Crunch/Hi-Gain + 4 bass), Drive/Bass/Mid/Treble/Presence/Volume, tanh or tabulated valves 12AX7/6L6/EL34/6V6 (`src/dsp/valve/*.inc`, guitarix, GPL-2+), Dry/Wet, IN/OUT meters, parameter ramping (no zipper noise when turning knobs) |
| `svtpreamp` | Ampeg SVT bass preamp (SvtPreampBlock port from Bass.G): Ampeg tone stack (3rd-order IIR) + tabulated 12AX7 stage + 4.5 kHz cab roll-off, Dry/Wet, IN/OUT meters, parameter ramping |

**External modules** (`plugins/*.so`, ABI `include/mixg_plugin.h`, version 3): `mixg-lsp.so`, `mixg-calf.so`, `mixg-dragonfly.so`, `mixg-cab.so` — built with the project (when `extern/*` is present) into `build/plugins/` and loaded by the engine at start; registered like built-in kernels (params, meters, UI plots/PLOT).

**CLAP host** (`src/clap`): scanning, loading, state/params, meters and plots from CLAP plugins, dynamic plots for the UI.

> Native `ampsim`/`svtpreamp` are ported from Bass.G (GPL-3.0+); sources live in `src/dsp/AmpSim.*`, `src/dsp/SvtPreamp.*`, `src/dsp/ValveTables.h`.

### UI (web, `web/ui/`)

- **Start screen**: HW device selection (opens with max input/output channels), rate/block, Start button; plugin scan progress (`boot-screen.js`, `start-dialog.js`). The engine does not start by itself by default — it is started from the UI/API (`--no-start`).
- **Top menu**: `MIX`, `CHANNELS`, `SUBGROUP`, `FX`, `AUX`, `PLAYER`, `SETTINGS` (tabs in subtop): `CFG` (create/list entities, +MONO/+STEREO), `ROUTING` (IN/OUT matrix patching, stereo channels as `Ch-N (L/R)`), `AUDIO` (device, start/stop), `SCENE` (shows/scenes), `THEME`. Top-right summary: meters, **DSP**, **PDC** (total system latency in ms), **XRUN**.
- **MIX / VIEW** — strips of the selected set; **EDIT** — CFG of the selected strip + 8 slots (uniform style, empty slots never shift), universal strip, navigation chips (selected channel on the left, others in a ribbon, master on the right), side rail.
- **SENDFX / SENDAUX** — channel send strips into the selected bus, bus buttons in subtop.
- **Plugin picker**: two columns (filters by kind: native/CLAP, category, vendor + search), picks up new kernels dynamically.
- **Plugin graphical UIs**: EQ8/PEQ (RTA up to 512 bins, response curve, GR band from point D, key-filter curve, sidechain), GEQ (full-area sliders), **Gate/Compressor** (IN meter, THR fader, Levels — IN/OUT peaks up and GR down, transfer graph, GR/SC/OUT meters; Sidechain / processor / Dry-Wet sections), **Amp Sim / SVT Preamp / Cabinet IR** in the same style (IN/OUT meters, knob sections, Dry/Wet), LSP/Calf/Dragonfly panels; knobs, drag-handles (drag = frequency/gain, pinch/wheel = Q), uniform size and style, meters/peaks polled in sync with the metering rate (`meterHz`).
- **Plugin presets** — bar above the slot in EDIT (save/load/delete; files `~/.config/mixg/presets/<type>/`).
- **Shows and scenes** (SETTINGS → SCENE): a show = a set of scenes, a scene = a mix snapshot (audio + UI layout); create/select show, save/recall/rename/delete scene (`~/.config/mixg/shows/<show>/`).
- **PLAYER** — full player screen (left/right halves): transport (PREV/PLAY/STOP/NEXT/LOOP, **SAVE PATCH**), file channels (gain knob, MUTE/SOLO, assigned channel names, waveform/progress; long tap/click — assign a channel), playlist track list (autoPlay ▶/■, drag & drop, move, delete, file library) (playlists in `~/.config/mixg/playlists/`, per-track state in `~/.config/mixg/player/.peaks/`).
- **Theme**: `zed` (the only one) — the view layer is separated from logic (contract: element skeleton + theme visuals).
- Context menu (right click / long tap) is disabled; mouse and finger control; controls fit the window (no extra scrollbars).

## Build

```bash
# dependencies (once)
mkdir -p extern && git clone --depth 1 https://github.com/yhirose/cpp-httplib extern/cpp-httplib
mkdir -p extern/json && git clone --depth 1 https://github.com/nlohmann/json /tmp/nlohmann-json \
  && cp -r /tmp/nlohmann-json/single_include/nlohmann extern/json/
# CLAP SDK (extern/clap/include) is already in the repo (MIT), no clone needed

# optional: external DSP modules
sh tools/fetch_calf.sh          # extern/calf (LGPL-2.1)
sh tools/fetch_dragonfly.sh     # extern/dragonfly-reverb (GPL-3)
sh tools/lsp/fetch_lsp.sh       # lsp-dsp-units into ~/.cache/mixg/lsp-dspu

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
# optional: -DMIXG_LSP_DSP=ON -DMIXG_LSP_DSP_ROOT=~/.cache/mixg/lsp-dspu
cmake --build build -j"$(nproc)"
```

Requirements: ALSA (`libasound2-dev`), GCC 11+ / Clang 14+, CMake ≥ 3.22, `pkg-config`. For the LSP module — `libsndfile`, `expat`.
CMake options: `MIXG_LSP_DSP` (EQ8 acceleration via lsp-dsp-units, static link), `MIXG_SPECTRUM_BINS` (RTA bins, default 512), `MIXG_SANITIZE`, `MIXG_TSAN`.

External DSP modules are built only when `extern/*` is present (otherwise a status message and skip).

## Run

```bash
./build/mixg --in default --out default --period 64 --port 8080
# console mode without auto-starting audio (device is chosen in UI/API):
./build/mixg --no-start --port 8080
# then in a browser: http://localhost:8080/ui/index.html  (http needed, not file://; /ui/ also works)
```

> Without `--no-start` the engine immediately tries to start on `default → default` (48 kHz, block 64);
> if the device is unavailable, the server still comes up and waits for it in the background.
> With `--no-start` audio is not started — the page shows the start screen with HW device selection;
> device and rate/block (32…1024) are chosen there, audio starts only via the Start button/API.

| Flag | Meaning |
|---|---|
| `--in <pcm>` | ALSA capture (`default`, `hw:XR18`, `null`) |
| `--out <pcm>` | ALSA playback |
| `--period <n>` | frames per block (default 64; UI up to 1024) |
| `--periods <n>` | buffer periods (default 3) |
| `--in-ch` / `--out-ch` | channel count (0 = auto by device) |
| `--transport <t>` | `alsa` (recommended) or `pipewire` |
| `--rt-prio <n>` | RT thread SCHED_FIFO priority (`0` = no SCHED_FIFO; unset — 80) |
| `--rt-cpus <l>` | cores for the RT thread; unset — `isolcpus` from `/proc/cmdline` |
| `--irq-cpus <l>` | pin ALSA threads to cores |
| `--bind` / `--port` | HTTP address and port |
| `--no-start` | HTTP only; the engine is started via API/UI |
| `--no-rt-tune` | do not apply RT tuning at startup (applied by default when root) |

In the background:

```bash
sh run.sh                 # start
sh run.sh restart         # restart
# XR18 (18×18, S32/48k) — 64 samples, as in benchmarks and load tests:
sh run.sh restart --in plughw:0,0 --out plughw:0,0 --in-ch 18 --out-ch 18 --period 64
```

> **XR18 (Behringer, USB, S32, 48 kHz only).** Typical console launch — `--in plughw:0,0 --out plughw:0,0 --period 64 --in-ch 18 --out-ch 18`.
> The engine itself substitutes `hw:` with `plughw:` for non-FLOAT devices (libasound conversion to S32/interleaved; direct `hw:` with FLOAT is also supported).
> Period: UI offers 32…1024, engine accepts up to 8192 (the device/plug layer may impose its own — the engine converts frames then).
> On XR18 64/96/128 are verified: A/B measurement `tools/alsa_ab_results.md` — 0 xrun/drift (`wait` model, no `snd_pcm_link`).
> Load tests (0 xrun): 1 hour @ 128 under full synthetic load (18 channels, 5 subgroups, 5 AUX, 4 FX, master, RTA 512 bins, ~32% DSP — `LOADTEST_1H_2026-12-10.md`); 1 h 09 min @ 64 on a real user model (10 channels, 3 buses, 2 FX, ~19 plugins, 16-ch player, ~60% external CPU load — DSP ~5–8%, peak processing 276/1333 µs). The 48-sample block is verified: it starts and holds 0 xrun after RT tuning (no hour-long 48-sample log was saved).
> Stability at small blocks 48/64 depends on CPU tuning (governor, C-states, xHCI IRQ on RT cores — see below): without it xruns appear (`LOADTEST_10M_BLOCK64_2026-12-10.md`: 39 xrun before tuning → 0 after, `RT_TUNING_2026-12-10.md`), and the engine survives them (drop+prepare, no connection loss). Known limitations/bugs — in [LESSONS.md](LESSONS.md) and commits; the project is under development.

### RT stability (needed for small blocks 32–128)

The key to zero xruns is the RT thread on **isolated cores** (`isolcpus`), CPU in `performance`, C-states disabled and the USB card IRQ on the same cores as the RT thread. **The tuning is applied automatically at startup**: `sh run.sh` calls `sudo -n sh tools/rt_tune.sh` (if passwordless sudo is available; otherwise a warning), and the `mixg` binary itself, when started as root (`sudo ./build/mixg …`), applies it at startup — `governor=performance`, C-states off, xHCI IRQ on RT cores, `rt_runtime=-1`, `watchdog=0`, holding `cpu_dma_latency=0`. Disable: `MIXG_NO_RT_TUNE=1` or the `--no-rt-tune` flag. Manually: `sudo sh tools/rt_tune.sh`. In `/proc/cmdline`:

```
isolcpus=0,1 nohz_full=0,1 rcu_nocbs=0,1 irqaffinity=2,3
```

The engine pins the RT thread to isolcpus itself (`--rt-cpus` is optional). If RT runs on non-isolated cores or the xHCI IRQ is on control cores — periodic xruns (`snd_pcm_wait` waits 10–20 ms). `tools/rt_tune.sh` has a known caveat: the audio card IRQ must be returned to the RT cores after the global `irqaffinity` setup. Details — [RT_TUNING_2026-12-10.md](RT_TUNING_2026-12-10.md), load measurements — [LOADTEST_1H_2026-12-10.md](LOADTEST_1H_2026-12-10.md), [docs/stress-2026-12-03-2h-64smp.md](docs/stress-2026-12-03-2h-64smp.md).

### Bench without hardware (`snd-aloop`)

```bash
sh tools/virtual-device.sh start      # needs sudo: modprobe snd-aloop
MIXG_SESSIONS=/tmp/s sh run.sh restart --in plughw:Loopback,1,0 --in-ch 4 --out default --period 256
sh tools/virtual-device.sh stop
```

Keep the period equal to the aloop buffer (`modprobe snd-aloop` defaults to 256 frames), otherwise `plughw` starts reconnecting and the meters show silence. Noise generators for load tests — `tools/loadtest_*.py`, `tools/full_load_18.py`, `tools/load_full.py`.

## API (HTTP/JSON)

All responses are JSON; POST parameters are a JSON body. Main routes:

| Group | Endpoints |
|---|---|
| State | `GET /api/status`, `/api/state`, `/api/devices`, `/api/device/caps?id=`, `/api/routing`, `/api/plugins` |
| Engine | `POST /api/engine/start`, `/api/engine/stop`; `POST /api/tempo`; `POST /api/plugins/scan`, `GET /api/plugins/scan/status` |
| Model | `POST /api/strip/add|remove`, `/api/bus/add`, `/api/aux/add`, `/api/fx/add`, `/api/entity/update|remove`, `/api/out/add`, `/api/output/patch`, `/api/output/set`, `/api/route` |
| Parameters | `POST /api/param` (fast path: `{target,ch,param,value}` — atomic, no plan rebuild) |
| Slots | `POST /api/slot/add`, `/api/slot/add_plugin`, `/api/slot/remove`, `/api/slot/bypass`, `/api/slot/move`, `/api/slot/param`, `/api/slot/params`, `/api/slot/sidechain`, `/api/slot/state`, `/api/slot/state/upload`; `GET /api/slot/meters`, `/api/slot/plot`, `/api/slot/plots`, `/api/slot/capture`, `/api/slot/outputs` |
| Meters/spectrum | `GET /api/meters`; SSE `GET /api/frames?hz=20` (all meters in one stream); `GET /api/spectrum`, SSE `/api/spectrum/stream?kind=&ch=&slot=&hz=&bins=`, `POST /api/spectrum/tap` |
| Sessions/scenes | `GET /api/session/list`, `/api/session/layout`, `POST /api/session/save|load`, `DELETE /api/session/remove`, `POST /api/clip/clear` (legacy format; the UI moved to shows/scenes) |
| Shows/scenes | `GET /api/show/list`, `POST /api/show/create|select`, `DELETE /api/show/remove?name=`; `GET /api/show/scene/list?show=`, `POST /api/show/scene/save|recall|rename`, `DELETE /api/show/scene/remove?show=&name=` |
| Presets | `GET /api/presets/list?type=`, `POST /api/presets/save|load`, `DELETE /api/presets/remove?type=&name=` |
| Player | `GET /api/player/status` (`decoded`, `streamDone`, `next`, `nextIndex`, `currentIndex`, `mix`), `POST /api/player/load` (multipart `file` or `{path}`), `/unload`, `/play`, `/pause`, `/stop`, `/seek {frame\|pos}`, `/loop {on}`, `/channel {ch,gain\|gain_db,mute,solo}` (persisted per track), `/mix_reset`, `GET /api/player/waveform[?path=]`, `/library`; per-track patch: `GET /api/player/patch`, `POST /api/player/patch/save\|apply`; `POST /api/player/upload`, `/load_from_playlist`, `/jump {index}`, `/next\|prev` |
| Playlists | `GET /api/playlist/list|get`, `POST /api/playlist/create|select|rename|add|remove_track|move_track`, `DELETE /api/playlist/remove` |

Example:

```bash
curl -X POST localhost:8080/api/engine/start -H 'Content-Type: application/json' \
  -d '{"transport":"alsa","in_device":"plughw:Loopback,1,0","out_device":"default","rate":48000,"period":128,"in_ch":4}'
```

Meters: `GET /api/frames` — SSE stream (the whole frame: meters/levels of all channels/buses/FX/AUX/master in one packet; `hz` limited to 1…60, default 20) — fewer requests over Wi-Fi. Spectrum: SSE `/api/spectrum/stream` — on subscription (~20 FFT/s), `bins` from 16 to `MIXG_SPECTRUM_BINS` (default 512).

## Tests

```bash
cd build && ctest --output-on-failure          # ctest -N → ~35 tests (more with extern/*): eq8, gate,
                                               # comp, fx, routing, pdc, sidechain, solo, auxfx,
                                               # slotmove/slotparams, plan, fastpath, spectrum, clap,
                                               # session, cfgmodel, entityops, lsp_*/calf/dragonfly
python3 tests/api_smoke.py                     # HTTP API on null I/O (no sound card needed)
```

Sanitizers:

```bash
cmake -S . -B build-asan -DMIXG_SANITIZE=ON -DCMAKE_BUILD_TYPE=Debug && cmake --build build-asan && (cd build-asan && ctest)
cmake -S . -B build-tsan -DMIXG_TSAN=ON -DCMAKE_BUILD_TYPE=Debug && cmake --build build-tsan
```

## Layout

```
src/core      types, DSP utilities, SPSC queue, deferred free, Spectrum (FFT/RTA)
src/alsa      ALSA engine (mmap, xrun recovery) — the only audio syscall layer
src/transport ALSA/PipeWire transport (PipeWire optional)
src/dsp       native kernels: eq8, gate, comp, delay, delayfx, reverb, gen;
              LSP kernels (Lsp*.cpp), Calf (Calf*.cpp), Dragonfly (Dragonfly*.cpp), GlobalTempo.h
src/plan      model, plan compiler, execution nodes (StripRun, BusRun, BusFxRun, AuxFxRun,
              SendMix, PlanRouting, PlanPdc), KernelRegistry (built-in + external .so)
src/control   session: atomic plan publication, ctrl thread, EntityOps, FastPath, SessionStore,
              Player (multichannel file player)
src/net       HTTP/JSON API (Api*, ApiMixer, ApiEngine, ApiPlugins, ApiFrames, ApiSession,
              ApiClapState, ApiPresets, ApiShow, ApiPlayer)
src/clap      CLAP host: Scanner, PluginBridge, ClapKernel
plugins/      external module ABI (lsp, calf, dragonfly) → build/plugins/*.so
include/      mixg_plugin.h — C ABI of external DSP modules
web/ui        web UI (ES modules + theme CSS)
tests         C++ behavioural tests, benchmarks, API smoke, loadtest scripts
tools         load tests, virtual device, lsp/fetch, LSP bench
docs          architecture notes (sidechain, mono-stereo, lsp_catalog, dsp_lsp_port, …)
```

## Licenses and DSP provenance

The project is distributed under **GNU GPL-3.0-or-later** (`LICENSE`, notes in `NOTICE`).
GPL-3.0 is chosen as compatible with all third-party DSP components.

| Component | Origin | License | How it is shipped |
|---|---|---|---|
| `src/`, `web/ui`, own kernels (`eq8`, `gate`, `comp`, `delay`, `delayfx`, `reverb`, `gen`) | MIX.G (goodeeny) | **GPL-3.0-or-later** | sources in repo |
| LSP kernels (`Lsp*.cpp`) | LSP Plugins / `lsp-dsp-units` | **LGPL-3.0-or-later** (GPL-3.0) | separate module `mixg-lsp.so`; text — `licenses/LGPL-3.0-LSP.txt` |
| Calf kernels (`CalfChorus`, `CalfPhaser`) | Calf Studio Gear (`extern/calf`) | **LGPL-2.1-or-later** | separate module `mixg-calf.so`; text — `licenses/LGPL-2.1-Calf.txt` |
| Dragonfly kernels (`Dragonfly*`) | Dragonfly Reverb (`extern/dragonfly-reverb`) | **GPL-3.0** | separate module `mixg-dragonfly.so`; text — `licenses/GPL-3.0-Dragonfly.txt` |
| `extern/clap/include` | CLAP SDK (free-audio, tag 1.2.2) | MIT | headers in repo |
| `extern/cpp-httplib` | yhirose | MIT | headers (at build time) |
| `extern/json` | nlohmann | MIT | headers (at build time) |

Practice: LGPL/GPL libraries are not linked into the main `mixg` binary; each lives in its own `.so` module loaded via C ABI (`include/mixg_plugin.h`). When distributing binary modules, accompany them with their sources and license texts (they are in `licenses/` and in `extern/*/COPYING|LICENSE`). CLAP plugins (AmpForge/Bass.G) are external and not part of the project.

---

More about architecture, the plan compiler (PDC, solo, routing) — [ARCHITECTURE.en.md](ARCHITECTURE.en.md); experience notes — [LESSONS.en.md](LESSONS.en.md); LSP catalog and DSP port — [docs/lsp_catalog.md](docs/lsp_catalog.md), [docs/dsp_lsp_port.md](docs/dsp_lsp_port.md).
