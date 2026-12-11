#!/usr/bin/env python3
# MIX.G — нагрузочный тест (по спецификации пользователя).
# 18 каналов: gate, eq8, comp
# 5 сабгрупп: eq8, comp
# 5 AUX-шин: peq(lspeq16), comp, limiter(lsplimiter)
# 4 FX: (reverb,eq8,comp) и (delay,eq8,comp) — чередуются
# мастер: peq, comp, limiter
import json, sys, time, urllib.request

BASE = "http://127.0.0.1:8080"
DURATION = int(sys.argv[1]) if len(sys.argv) > 1 else 600

def post(path, body=None):
    data = json.dumps(body or {}).encode()
    req = urllib.request.Request(BASE + path, data=data,
                                 headers={"Content-Type": "application/json"}, method="POST")
    try:
        with urllib.request.urlopen(req, timeout=10) as r:
            return json.loads(r.read() or b"{}")
    except Exception as e:
        return {"error": str(e)}

def get(path):
    with urllib.request.urlopen(BASE + path, timeout=10) as r:
        return json.loads(r.read() or b"{}")

def add_slots(kind, ch, types):
    for t in types:
        r = post("/api/slot/add", {"ch": ch, "type": t, "kind": kind})
        if r.get("error"): print(f"    ! slot {kind}/{ch} {t}: {r['error']}")

print("== модель ==")
for i in range(5): post("/api/bus/add", {"name": f"BUS {i+1}"})
for i in range(5): post("/api/aux/add", {"name": f"AUX {i+1}"})
for i in range(4): post("/api/fx/add", {"name": f"FX {i+1}"})
st = get("/api/state")
nch = len(st.get("strips", []))
print(f"  channels={nch} buses={len(st['buses'])} auxes={len(st['auxes'])} fx={len(st['fx'])}")

print("== слоты ==")
t0 = time.time()
for ch in range(nch):
    add_slots("strip", ch, ["gate", "eq8", "comp"])
for b in range(5):
    add_slots("bus", b, ["eq8", "comp"])
for a in range(5):
    add_slots("aux", a, ["lspeq16", "comp", "lsplimiter"])
for f in range(4):
    chain = ["reverb", "eq8", "comp"] if f % 2 == 0 else ["delay", "eq8", "comp"]
    add_slots("fx", f, chain)
# мастер
for t in ["lspeq16", "comp", "lsplimiter"]:
    r = post("/api/slot/add", {"ch": 0, "type": t, "kind": "master"})
    if r.get("error"): print(f"    ! master {t}: {r['error']}")
print(f"  slots done {time.time()-t0:.1f}s")

print("== патч ==")
# Каналы распределены по 5 сабгруппам (равномерно), + посылы во ВСЕ AUX и FX.
NAUX = 5
NFX  = 4
for ch in range(nch):
    post("/api/route", {"strip": ch, "group": ch % 5})
    for a in range(NAUX):
        post("/api/route", {"strip": ch, "aux": a, "level_db": -18.0, "pre": True})
    for f in range(NFX):
        post("/api/route", {"strip": ch, "fx": f, "level_db": -18.0, "pre": False})
print(f"  routed: groups ch%5, sends -> {NAUX} AUX (pre) + {NFX} FX (post)")

time.sleep(1)
d = get("/api/status")
print(f"== мониторинг {DURATION}s (block={d.get('period','?')}) ==")
start = time.time(); last_x = None; min_xr = None; samples = []
while time.time() - start < DURATION:
    try:
        d = get("/api/status")
    except Exception as e:
        print("  status err", e); time.sleep(2); continue
    x = d.get("xruns", 0)
    if min_xr is None: min_xr = x
    if last_x is not None and x > last_x:
        print(f"  [{int(time.time()-start):>4}s] XRUN +{x-last_x} (total {x}) "
              f"proc={d.get('avg_proc_us',0):.0f} maxproc={d.get('max_proc_us')} "
              f"maxwake={d.get('max_wake_us')} dsp={d.get('dsp_load_pct',0):.1f}% "
              f"late2x={d.get('late_2x')} late20x={d.get('late_20x')}")
    last_x = x
    samples.append((d.get('dsp_load_pct',0), d.get('avg_proc_us',0), d.get('max_proc_us')))
    time.sleep(1)

d = get("/api/status")
print("== ИТОГ ==")
print(f"  xruns total: {d.get('xruns')} (прирост {(d.get('xruns') or 0)-min_xr})")
print(f"  dsp%: {d.get('dsp_load_pct'):.2f}  proc: {d.get('avg_proc_us'):.1f}us  maxproc: {d.get('max_proc_us')}us")
print(f"  wake: {d.get('avg_wake_us'):.0f}us maxwake: {d.get('max_wake_us')}us late2x/20x: {d.get('late_2x')}/{d.get('late_20x')}")
print(f"  device_lost: {d.get('device_lost')}")
if samples:
    dsp=[s[0] for s in samples]; mp=[s[2] or 0 for s in samples]
    print(f"  dsp min/avg/max: {min(dsp):.1f}/{sum(dsp)/len(dsp):.1f}/{max(dsp):.1f}%  maxproc peak: {max(mp)}us")
