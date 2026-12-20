# MIX.G × PipeWire — working settings and discovered pitfalls
[English](pipewire-transport.en.md) | [Русский](pipewire-transport.md)

Revision 2026-12-04, branch `feature/pipewire-transport`, XR18 18×18 @ 48k.

## Final state

```
proc   22 µs  |  max 97 µs  |  xruns 0  |  links 36  |  dur=64 stable
```

## Files and what they do

| File | Where | Why |
|---|---|---|
| `tools/pipewire/99-mixg.conf` | `~/.config/pipewire/pipewire.conf.d/` | **quantum fixed to 64** (min=max=force), quantum-locked |
| `tools/pipewire/wireplumber/51-mixg-xr18.conf` | `~/.config/wireplumber/wireplumber.conf.d/` | XR18 `priority.driver=1000000` above the Dummy driver |
| `tools/pipewire/pipewire.systemd.conf` | `~/.config/systemd/user/pipewire.service.d/` | `CPUAffinity=0 1` — RT threads on isolated cores |
| `tools/pipewire/install.sh` | — | installs the first two + the systemd drop-in |
| `tools/pipewire/link_xr18.sh` | — | 36 links XR18 ↔ MIX.G |

## Pitfalls (in order, with symptoms)

### 1. A config in `pipewire.conf.d/` overwrites rather than extends

Symptom: `pipewire: could not load mandatory module "libpipewire-module-protocol-native"`,
`status=239/CACHE_DIRECTORY`, the daemon does not start.

Cause: if you write `context.modules = [...]` in a drop-in, it **replaces**
the whole module list of the base config.

Rule: a drop-in should contain only `context.properties`. Do not touch `context.modules`.

### 2. `PW_KEY_FORMAT_DSP` is not an arbitrary string

Symptom: the node exists, ports exist, but `process()` is never called,
the node is `suspended`.

Cause: `pw_properties_new(PW_KEY_FORMAT_DSP, "32 bit float planar")` —
wrong DSP format name. Correct: **`"32 bit float mono audio"`**
(one planar plane per port).

### 3. `pw_filter_connect` + `pw_filter_set_active`

Symptom: after connect the node is SUSPENDED, `process()` does not run.

Cause: connect creates the node but does not activate it. An explicit
`pw_filter_set_active(filter, true)` under `pw_thread_loop_lock` is needed.

### 4. A node without links does not get a tick

Symptom: the node is `running`, but `pw-top` shows `QUANT 0`, `proc = 0`.

Cause: in a graph without a single “live” driver (Dummy/Freewheel
`suspended`) nothing ticks. Fixed by linking to a real card.

### 5. XR18 was not the graph driver

Symptom: `spa.alsa: hw:0c: follower delay:299 target:96 resync` every
2–20 seconds → **clicks with xruns = 0**.

Cause: `Dummy-Driver` (software timer) had
`priority.driver = 200000`, XR18 — 1000. The graph ticked from Dummy, while the card
ran on its own crystal; two oscillators drift → resync.

Solution: `priority.driver = 1000000` for XR18 via WirePlumber.

### 6. `api.alsa.period-size` breaks the quantum

Symptom: **crackle with xruns = 0**, `dur=64` at the start, `dur=32` later.

Cause: `api.alsa.period-size = 64` made PipeWire tick at half the
quantum. The DSP allocated buffers for 64 and got blocks of 32.

Solution: **do not set** period-size on the card; fix the quantum
(min=max=force=64, quantum-locked).

### 7. Ports are created before the config is applied

Symptom: `--in-ch 18`, but the node has 2 ports; `pw-link` connects only 4 of 36.

Cause: if PipeWire is not ready yet (or the card has not appeared), an early
`open()` falls back to the default 2 channels.

Solution: start the engine after `pw-cli ls Node` shows the
XR18; or check `in_ch/out_ch` in `/api/status` after start.

## Check after changes

```sh
# the quantum does not jump
grep -o "dur=[0-9]*" /tmp/mixg.log | sort -u     # only dur=64 should be there

# no resync
journalctl --user -u pipewire --since "-2min" | grep -c resync   # 0

# links in place
pw-link -l | grep -c MIX.G                                      # 72 (36 links × 2 lines)

# DSP
curl -s localhost:8080/api/status | python3 -m json.tool | grep -E "xruns|proc"
```
