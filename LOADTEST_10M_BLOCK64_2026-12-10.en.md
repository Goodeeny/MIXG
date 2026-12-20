MIX.G — 10-minute load test at block 64
=======================================
[English](LOADTEST_10M_BLOCK64_2026-12-10.en.md) | [Русский](LOADTEST_10M_BLOCK64_2026-12-10.md)

Branch: lazy-fft-256bins @ 3ba596c

Conditions
----------
Card: Behringer XR18, ALSA hw:0,0, 48 kHz, 18 in / 18 out
Block: 64 samples × 3 periods (DEADLINE 1333 µs)
CPU:   4 cores (RT 0,1; HTTP/FFT 2,3); IRQ 125 (XR18) → 0-1
Spectrum: RTA open (SSE), FFT ≤20 Hz, 512 bins
Duration: 600 s (10 min)
Load: same as the 1-hour run (tools/loadtest_gens.py) — 18 channels
(gen pink + gate + eq8 + comp), 5 buses, 5 AUX, 4 FX, master; sends to all AUX/FX.

RESULT
------
XRUN:      39 in 10 min (irregular, bursts of +2)
DSP load:  avg 24.9 % (min 13.4 / max 37.4)
avg proc:  468.2 µs
max proc:  786 µs (peak; deadline 1333 µs → processing headroom exists)
max wake:  9186 µs  ← IMPORTANT: a scheduler/wake-up pause
late 2x/20x: 0/0
lost:      no

ANALYSIS
--------
At block 64 the deadline is 1333 µs, while maxproc is only 786 µs — processing is NOT the
cause of XRUN (headroom >40 %). XRUNs come from WAKE-UPS: maxwake = 9186 µs — on
that tick the RT thread woke up late (load on RT cores, IRQ, scheduler
or competing tasks), and the buffer ran dry. This is typical for 64
samples: any pause >1.3 ms = overrun.

Conclusion: at 64 the engine is CPU-stable (dsp 25 %, maxproc 786), but sensitive
to wake-up jitter (maxwake up to ~9 ms) → rare XRUNs (~4/min).

Log: /tmp/lt64.log (full, with a heartbeat every minute)
