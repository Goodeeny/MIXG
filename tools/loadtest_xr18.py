#!/usr/bin/env python3
# MIX.G — нагрузочный тест на XR18.
# 18 каналов × 5 слотов, 5 сабгрупп × 5, 6 AUX × 5, 4 FX × 5.
# Патч: каналы в группы (round-robin), посылы в AUX/FX, группы в мастер,
# мастер → OUT 17/18. Затем 10 минут мониторинг xrun/proc/wake.
import json, time, urllib.request, sys

BASE = "http://127.0.0.1:8080"
DURATION = int(sys.argv[1]) if len(sys.argv) > 1 else 600   # секунд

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

TYPES = ["eq8", "comp", "gate", "delay", "reverb"]  # 5 разных нативных

def fill_slots(kind, ch, n=5):
    for s in range(n):
        t = TYPES[s % len(TYPES)]
        post("/api/slot/add", {"ch": ch, "type": t, "kind": kind})

print("== создание модели ==")
# Сабгруппы
for i in range(5):
    r = post("/api/bus/add", {"name": f"BUS {i+1}"})
print("  buses:", len(get("/api/state").get("buses", [])))
# AUX
for i in range(6):
    post("/api/aux/add", {"name": f"AUX {i+1}"})
print("  auxes:", len(get("/api/state").get("auxes", [])))
# FX
for i in range(4):
    post("/api/fx/add", {"name": f"FX {i+1}"})
print("  fx:", len(get("/api/state").get("fx", [])))

st = get("/api/state")
nch = len(st.get("strips", []))
print(f"  channels: {nch}")

print("== слоты (по 5) ==")
t0 = time.time()
for ch in range(nch):
    fill_slots("strip", ch)
print(f"  channels slots done {time.time()-t0:.1f}s")
for b in range(5):
    fill_slots("bus", b)
for a in range(6):
    fill_slots("aux", a)
for f in range(4):
    fill_slots("fx", f)
print(f"  all slots done {time.time()-t0:.1f}s")

print("== патч ==")
# Каналы текут в группы round-robin (groupAssign) + шлют в AUX/FX.
for ch in range(nch):
    g = ch % 5
    post("/api/route", {"strip": ch, "group": g})
    # посылы: AUX (pre) и FX (post) — ключи aux/fx, сервер сам считает индекс.
    post("/api/route", {"strip": ch, "aux": ch % 6, "level_db": -12.0, "pre": True})
    post("/api/route", {"strip": ch, "fx": ch % 4, "level_db": -12.0, "pre": False})
print("  routed channels -> groups/aux/fx")

# Выходы: master на OUT 17/18 (phys 16,17)
for o in (16, 17):
    post("/api/out/add", {"phys": o})
# патч мастер L/R в эти выходы
st = get("/api/state")
outs = st.get("outs", [])
print("  outs now:", len(outs) if outs else "n/a")

time.sleep(1)

print(f"== мониторинг {DURATION}s ==")
start = time.time()
last_x = None
samples = []
min_xr = None
while time.time() - start < DURATION:
    try:
        d = get("/api/status")
    except Exception as e:
        print("  status error", e); time.sleep(2); continue
    x = d.get("xruns", 0)
    if min_xr is None: min_xr = x
    if last_x is not None and x > last_x:
        print(f"  [{int(time.time()-start):>4}s] XRUN +{x-last_x} (total {x}) "
              f"proc={d.get('avg_proc_us',0):.0f}us wake={d.get('avg_wake_us',0):.0f}us "
              f"maxwake={d.get('max_wake_us',0)}us dsp={d.get('dsp_load_pct',0):.1f}% late2x={d.get('late_2x')} late20x={d.get('late_20x')}")
    last_x = x
    samples.append((d.get('dsp_load_pct',0), d.get('avg_proc_us',0), d.get('max_wake_us',0)))
    time.sleep(1)

d = get("/api/status")
print("== ИТОГ ==")
print(f"  xruns total: {d.get('xruns')}  (start {min_xr}, прирост {(d.get('xruns') or 0)-min_xr})")
print(f"  dsp%: {d.get('dsp_load_pct'):.2f}  proc: {d.get('avg_proc_us'):.1f}us  maxproc: {d.get('max_proc_us')}us")
print(f"  wake: {d.get('avg_wake_us'):.0f}us  maxwake: {d.get('max_wake_us')}us  late2x/20x: {d.get('late_2x')}/{d.get('late_20x')}")
print(f"  device_lost: {d.get('device_lost')}")
if samples:
    dsp = [s[0] for s in samples]
    print(f"  dsp min/avg/max: {min(dsp):.2f}/{sum(dsp)/len(dsp):.2f}/{max(dsp):.2f}%")
