#!/usr/bin/env python3
"""MIX.G — нагрузка с живым сигналом на всех каналах.

Конфигурация по запросу:
  24 канала × 8 слотов,  ВСЕ каналы слушают физический вход 0
  8 шин     × 8 слотов
  8 AUX     × 8 слотов
  4 FX      × 8 слотов
  мастер    × 8 слотов
= (24+8+8+4+1) × 8 = 360 ядер

Цепочка канала: gate + eq8×6 + comp — самый тяжёлый нативный состав.
Все EQ8 — с ненулевыми полосами (реальная работа, не flat).

Подайте живой сигнал на вход XR18 #1 (физический канал 1) — его увидят
все 24 канала.
"""
import json
import sys
import time
import urllib.request
import urllib.error

BASE = "http://localhost:8080"
CHANNELS = 24
BUSES    = 8
AUXES    = 8
FXS      = 4
PHYS_IN  = 0            # все каналы на вход 0
CHAIN    = ["gate", "eq8", "comp", "eq8", "eq8", "eq8", "eq8", "eq8"]
BAND_GAIN = ((2, 2.0), (3, 3.0), (5, -2.0), (6, 1.5))


def post(path, body):
    data = json.dumps(body).encode()
    req = urllib.request.Request(BASE + path, data=data,
                                 headers={"Content-Type": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=15) as r:
            return json.loads(r.read().decode())
    except urllib.error.HTTPError as e:
        return json.loads(e.read().decode() or "{}")


def get(path):
    with urllib.request.urlopen(BASE + path, timeout=15) as r:
        return json.loads(r.read().decode())


def fill_chain(kind, ch):
    n = 0
    for t in CHAIN:
        if post("/api/slot/add", {"ch": ch, "type": t, "kind": kind}).get("ok"):
            n += 1
    return n


def set_eq_gains(kind, ch):
    n = 0
    for si, t in enumerate(CHAIN):
        if t != "eq8":
            continue
        for band, g in BAND_GAIN:
            post("/api/slot/param", {"ch": ch, "slot": si, "kind": kind,
                                     "param": band * 6 + 1, "value": g})
            n += 1
    return n


def main():
    st = get("/api/status")
    if not st.get("running"):
        print("движок не запущен")
        return 1
    t0 = time.time()

    # --- каналы: 24, все на вход 0 ---
    stt = get("/api/state")
    need = CHANNELS - len(stt["strips"])
    for i in range(need):
        post("/api/strip/add", {"name": "CH %d" % (len(stt["strips"]) + i + 1),
                                "input": PHYS_IN})
    for c in range(CHANNELS):
        # ВСЕ на один вход — так живой сигнал слышен во всех каналах
        post("/api/entity/update", {"kind": "strip", "ch": c, "input": PHYS_IN})
        fill_chain("strip", c)
        set_eq_gains("strip", c)
    print("каналы: %d × %d (вход %d) (%.1fs)" %
          (CHANNELS, len(CHAIN), PHYS_IN, time.time() - t0))

    # --- шины ---
    stt = get("/api/state")
    for _ in range(max(0, BUSES - len(stt["buses"]))):
        post("/api/bus/add", {})
    for b in range(BUSES):
        fill_chain("bus", b)
        set_eq_gains("bus", b)
        post("/api/param", {"target": "bus", "ch": b, "param": "faderDb", "value": -6.0})
    per = max(1, (CHANNELS + BUSES - 1) // BUSES)
    for c in range(CHANNELS):
        post("/api/route", {"strip": c, "group": min(c // per, BUSES - 1)})
    print("шины: %d (%.1fs)" % (BUSES, time.time() - t0))

    # --- AUX ---
    stt = get("/api/state")
    for _ in range(max(0, AUXES - len(stt["auxes"]))):
        post("/api/aux/add", {})
    for a in range(AUXES):
        fill_chain("aux", a)
        set_eq_gains("aux", a)
    for c in range(CHANNELS):
        post("/api/route", {"strip": c, "aux": c % AUXES, "level_db": -12.0})
    print("aux: %d (%.1fs)" % (AUXES, time.time() - t0))

    # --- FX ---
    stt = get("/api/state")
    for _ in range(max(0, FXS - len(stt["fx"]))):
        post("/api/fx/add", {})
    for f in range(FXS):
        fill_chain("fx", f)
        set_eq_gains("fx", f)
        post("/api/param", {"target": "fx", "ch": f, "param": "faderDb", "value": -9.0})
    for c in range(CHANNELS):
        post("/api/route", {"strip": c, "fx": c % FXS, "level_db": -15.0})
    print("fx: %d (%.1fs)" % (FXS, time.time() - t0))

    # --- мастер ---
    fill_chain("master", 0)
    set_eq_gains("master", 0)

    # --- сайдчейны: ch0 → comp ch1; bus0 → comp bus1 ---
    post("/api/slot/sidechain", {"kind": "strip", "ch": 1, "slot": 2,
                                 "enabled": True, "source": 0, "key_mode": 0})
    if BUSES > 1:
        post("/api/slot/sidechain", {"kind": "bus", "ch": 0, "slot": 2,
                                     "enabled": True, "source": 1, "key_mode": 0})

    print(summary(), flush=True)


def summary():
    st = get("/api/status")
    stt = get("/api/state")
    cnt = lambda l: sum(len(x.get("slots", [])) for x in l)
    s = cnt(stt["strips"]); b = cnt(stt["buses"])
    a = cnt(stt["auxes"]); f = cnt(stt["fx"])
    m = len(stt["master"]["slots"])
    pk = st.get("input_peaks") or []
    sig = round(max(pk) if pk else 0, 4)
    return ("ch=%d bus=%d aux=%d fx=%d | slots %d+%d+%d+%d+%d=%d | "
            "proc %.1fus max %dus | xruns %d | load %.1f%% | вход peak %.4f" % (
                len(stt["strips"]), len(stt["buses"]), len(stt["auxes"]), len(stt["fx"]),
                s, b, a, f, m, s + b + a + f + m,
                st["avg_proc_us"], st["max_proc_us"], st["xruns"],
                st["dsp_load_pct"], sig))


if __name__ == "__main__":
    sys.exit(main())
