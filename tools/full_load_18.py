#!/usr/bin/env python3
"""MIX.G — полноценный тест 18×18 с CLAP/native и длительным прогоном.

Расклад:
  18 каналов (все на физ. вход 0: живой сигнал) — разные цепочки:
     чётные: native gate + eq8 + comp
     нечётные: CLAP LSP gate_stereo + CLAP para_equalizer + native comp
  8 шин  × (eq8 + native comp)
  6 AUX  × eq8
  4 FX — 2 CLAP-ревера (LSP return) + 2 CLAP-делея (LSP art_delay)
  мастер × eq8 + comp
  сайдчейны: CH1.comp ← CH0; BUS0.comp ← BUS1
Потом прогон N секунд, семплируя /api/status, пишем в tools/load_report.txt.
"""
import json, sys, time, urllib.request, urllib.error

BASE = "http://localhost:8080"
LSP = "/usr/lib/clap/lsp-plugins.clap"
CH = 18
BUS = 8
AUX = 6
FX = 4
PHYS_IN = 0
DURATION = int(sys.argv[1]) if len(sys.argv) > 1 else 60

def post(path, body):
    data = json.dumps(body).encode()
    req = urllib.request.Request(BASE + path, data=data, headers={"Content-Type": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=15) as r:
            return json.loads(r.read().decode() or "{}")
    except urllib.error.HTTPError as e:
        try: return json.loads(e.read().decode() or "{}")
        except: return {}

def get(path):
    with urllib.request.urlopen(BASE + path, timeout=15) as r:
        return json.loads(r.read().decode())

def clap(ch, kind, pid, path=LSP):
    return post("/api/slot/add_plugin", {"ch": ch, "kind": kind, "plugin": {"path": path, "id": pid}}).get("ok")

def nat(ch, kind, t):
    return post("/api/slot/add", {"ch": ch, "kind": kind, "type": t}).get("ok")

def fill_native(ch, kind):
    n = nat(ch, kind, "gate"); n += nat(ch, kind, "eq8"); n += nat(ch, kind, "comp")
    # eq boost, чтобы сигнал жил
    post("/api/slot/param", {"ch": ch, "kind": kind, "slot": 1, "param": 2*6+1, "value": 2.0})
    return n

def fill_clap(ch, kind):
    n = clap(ch, kind, "in.lsp-plug.gate_stereo")
    n += clap(ch, kind, "in.lsp-plug.para_equalizer_x16_stereo")
    n += nat(ch, kind, "comp")
    return n

def main():
    st = get("/api/status")
    if not st.get("running"):
        print("движок не запущен"); return 1
    t0 = time.time()
    log = []

    stt = get("/api/state")
    for i in range(max(0, CH - len(stt["strips"]))):
        post("/api/strip/add", {"input": PHYS_IN})
    for c in range(CH):
        post("/api/entity/update", {"kind": "strip", "ch": c, "input": PHYS_IN})
        if c % 2 == 0: fill_native(c, "strip")
        else: fill_clap(c, "strip")
    print("каналы 18: native/CLAP вперемешку (%.1fs)" % (time.time()-t0)); sys.stdout.flush()

    stt = get("/api/state")
    for _ in range(max(0, BUS - len(stt["buses"]))):
        post("/api/bus/add", {})
    for b in range(BUS):
        fill_native(b, "bus")
        post("/api/param", {"target": "bus", "ch": b, "param": "faderDb", "value": -6.0})
    per = max(1, (CH + BUS - 1) // BUS)
    for c in range(CH):
        post("/api/route", {"strip": c, "group": min(c // per, BUS-1)})
    print("шины 8 (%.1fs)" % (time.time()-t0)); sys.stdout.flush()

    stt = get("/api/state")
    for _ in range(max(0, AUX - len(stt["auxes"]))):
        post("/api/aux/add", {})
    for a in range(AUX):
        nat(a, "aux", "eq8")
    for c in range(CH):
        post("/api/route", {"strip": c, "aux": c % AUX, "level_db": -12.0})
    print("AUX 6 (%.1fs)" % (time.time()-t0)); sys.stdout.flush()

    stt = get("/api/state")
    for _ in range(max(0, FX - len(stt["fx"]))):
        post("/api/fx/add", {})
    # FX0/FX1 — реверб, FX2/FX3 — дилей (CLAP LSP)
    clap(0, "fx", "in.lsp-plug.return_stereo")
    clap(1, "fx", "in.lsp-plug.return_stereo")
    clap(2, "fx", "in.lsp-plug.art_delay_stereo")
    clap(3, "fx", "in.lsp-plug.art_delay_stereo")
    for f in range(FX):
        post("/api/param", {"target": "fx", "ch": f, "param": "faderDb", "value": -9.0})
    for c in range(CH):
        post("/api/route", {"strip": c, "fx": c % FX, "level_db": -15.0})
    print("FX 4 (2 реверба + 2 дилея CLAP) (%.1fs)" % (time.time()-t0)); sys.stdout.flush()

    fill_native(0, "master")

    # сайдчейны
    post("/api/slot/sidechain", {"kind": "strip", "ch": 1, "slot": 2, "enabled": True, "source": 0, "key_mode": 0})
    post("/api/slot/sidechain", {"kind": "bus", "ch": 0, "slot": 2, "enabled": True, "source": 1, "key_mode": 0})

    def snap(tag):
        s = get("/api/status")
        return (f"{tag} t={time.time()-t0:6.1f}s | proc avg {s['avg_proc_us']:.0f}us "
                f"max {s['max_proc_us']:.0f}us | xruns {s['xruns']} | load {s['dsp_load_pct']:.1f}% "
                f"| wake {s.get('avg_wake_us',0):.0f}us")

    log.append(snap("start"))
    print(log[-1], flush=True)

    # прогон
    step = max(1, DURATION // 12)
    for i in range(0, DURATION, step):
        time.sleep(step)
        log.append(snap("run"))

    stt = get("/api/state")
    cnt = lambda l: sum(len(x.get("slots",[])) for x in l)
    s= cnt(stt["strips"]); b=cnt(stt["buses"]); a=cnt(stt["auxes"]); f=cnt(stt["fx"]); m=len(stt["master"]["slots"])
    summary = (f"ИТОГО: ch={len(stt['strips'])} bus={len(stt['buses'])} aux={len(stt['auxes'])} fx={len(stt['fx'])} "
               f"| слотов {s}+{b}+{a}+{f}+{m}={s+b+a+f+m}")
    log.append(summary); print(summary, flush=True)

    with open("tools/load_report.txt","w") as fh:
        fh.write("\n".join(log))
    print("отчёт → tools/load_report.txt", flush=True)

if __name__ == "__main__":
    sys.exit(main())
