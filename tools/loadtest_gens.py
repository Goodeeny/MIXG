#!/usr/bin/env python3
# MIX.G — нагрузочный тест с генераторами розового шума + ОТКРЫТЫМ спектром.
# 18 каналов: gen(pink) + gate, eq8, comp
# 5 сабгрупп: eq8, comp
# 5 AUX: peq(lspeq16), comp, limiter(lsplimiter)
# 4 FX: (reverb,eq8,comp) / (delay,eq8,comp)
# мастер: peq, comp, limiter
# Патч: группы ch%5, посылы во ВСЕ AUX(pre)+FX(post).
# Держит SSE /api/spectrum/stream открытым (FFT реально считается).
import json, sys, time, threading, urllib.request

BASE = "http://127.0.0.1:8080"
DURATION = int(sys.argv[1]) if len(sys.argv) > 1 else 120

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
        if r.get("error"): print(f"    ! {kind}/{ch} {t}: {r['error']}")

def set_param(kind, ch, slot, idx, value):
    post("/api/slot/param", {"ch": ch, "slot": slot, "param": idx, "value": value, "kind": kind})

# --- фоновый SSE-читатель спектра (держит подписчика → FFT считается) ---
sse_stop = False
sse_frames = [0]
def sse_reader():
    try:
        req = urllib.request.Request(BASE + "/api/spectrum/stream?kind=master&ch=-1&slot=-1&hz=20")
        with urllib.request.urlopen(req, timeout=5) as r:
            while not sse_stop:
                chunk = r.read(4096)
                if not chunk: break
                sse_frames[0] += 1
    except Exception:
        pass

print("== модель ==")
for i in range(5): post("/api/bus/add", {"name": f"BUS {i+1}"})
for i in range(5): post("/api/aux/add", {"name": f"AUX {i+1}"})
for i in range(4): post("/api/fx/add", {"name": f"FX {i+1}"})
st = get("/api/state"); nch = len(st.get("strips", []))
print(f"  channels={nch} buses={len(st['buses'])} auxes={len(st['auxes'])} fx={len(st['fx'])}")

print("== слоты (+ pink noise в слот 0 каналов) ==")
for ch in range(nch):
    add_slots("strip", ch, ["gen", "gate", "eq8", "comp"])
    set_param("strip", ch, 0, 2, 1.0)     # pink on
    set_param("strip", ch, 0, 3, 0.5)     # pink level (amp = 0.25)
for b in range(5):
    add_slots("bus", b, ["eq8", "comp"])
for a in range(5):
    add_slots("aux", a, ["lspeq16", "comp", "lsplimiter"])
for f in range(4):
    add_slots("fx", f, ["reverb", "eq8", "comp"] if f % 2 == 0 else ["delay", "eq8", "comp"])
for t in ["lspeq16", "comp", "lsplimiter"]:
    post("/api/slot/add", {"ch": 0, "type": t, "kind": "master"})

print("== патч ==")
for ch in range(nch):
    post("/api/route", {"strip": ch, "group": ch % 5})
    for a in range(5): post("/api/route", {"strip": ch, "aux": a, "level_db": -18.0, "pre": True})
    for f in range(4): post("/api/route", {"strip": ch, "fx": f, "level_db": -18.0, "pre": False})
print("  routed (pink noise -> groups/aux/fx)")

# Открываем спектр
threading.Thread(target=sse_reader, daemon=True).start()
time.sleep(1)
d = get("/api/status")
print(f"== мониторинг {DURATION}s (открыт RTA, FFT считается) ==")
start = time.time(); last_x = None; min_xr = None; samples = []
last_beat = 0
while time.time() - start < DURATION:
    try: d = get("/api/status")
    except Exception: time.sleep(2); continue
    x = d.get("xruns", 0)
    if min_xr is None: min_xr = x
    if last_x is not None and x > last_x:
        print(f"  [{int(time.time()-start):>4}s] XRUN +{x-last_x} (tot {x}) proc={d.get('avg_proc_us',0):.0f} "
              f"maxproc={d.get('max_proc_us')} dsp={d.get('dsp_load_pct',0):.1f}% late2x={d.get('late_2x')}", flush=True)
    last_x = x
    samples.append((d.get('dsp_load_pct',0), d.get('avg_proc_us',0), d.get('max_proc_us')))
    # heartbeat раз в 60с — для длинного (1ч) прогона видно прогресс
    el = int(time.time() - start)
    if el - last_beat >= 60:
        last_beat = el
        print(f"  [{el:>4}s] beat xruns={x} dsp={d.get('dsp_load_pct',0):.1f}% "
              f"proc={d.get('avg_proc_us',0):.0f} maxproc={d.get('max_proc_us')} sse~{sse_frames[0]}", flush=True)
    time.sleep(1)
sse_stop = True

d = get("/api/status")
print("== ИТОГ ==")
print(f"  xruns: {d.get('xruns')} (прирост {(d.get('xruns') or 0)-min_xr})")
print(f"  dsp%: {d.get('dsp_load_pct'):.2f} proc: {d.get('avg_proc_us'):.1f}us maxproc: {d.get('max_proc_us')}us")
print(f"  maxwake: {d.get('max_wake_us')}us late2x/20x: {d.get('late_2x')}/{d.get('late_20x')} "
      f"lost: {d.get('device_lost')} sse_frames~{sse_frames[0]}")
if samples:
    dsp=[s[0] for s in samples]; mp=[s[2] or 0 for s in samples]
    print(f"  dsp min/avg/max: {min(dsp):.1f}/{sum(dsp)/len(dsp):.1f}/{max(dsp):.1f}%  maxproc peak: {max(mp)}us")
