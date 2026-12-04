#!/usr/bin/env python3
"""MIX.G — максимальная нагрузка для RT-прогона (PipeWire-ветка).

Конфигурация по запросу:
  24 канала × 8 слотов (все EQ8 — самое тяжёлое из нативных ядер)
  16 шин   × 8 слотов
  10 AUX   × 8 слотов
   8 FX    × 8 слотов
  мастер   × 8 слотов
  = 59 цепочек × 8 = 472 ядра

На каждый стрип: gate + eq8 + comp (+ eq8×5), все с ненулевыми полосами.
Сайдчейны: каналы 1..24 → компрессор своего сайдчейна? Нет — ограничение
домена: сайдчейн только chan→chan и bus→bus. Ставим kick(ch0)→bass(ch1),
и bus0→comp слушает bus1.

Уровни:
  каналы 0 дБ (в модель), группы -6 дБ, FX -9 дБ, aux -12 дБ посылом.
  Мастер без экстрим-клиппинга, но limiterThresh = 0 = жёсткий clamp — это
  нормально, сигнал на входах XR18 отсутствует, реального звука нет.

Использование:
    python3 tools/load_max.py [--keep] [--watch]
      --keep    не создавать заново существующие цепочки (idempotent)
      --watch   печатать сводку каждые 5 мин
"""
import json
import sys
import time
import urllib.request
import urllib.error

BASE = "http://localhost:8080"
CHANNELS = 24
BUSES    = 16
AUXES    = 10
FXS      = 8
SLOTS    = 8
# EQ8 (с ненулевыми полосами) — самое тяжёлое нативное ядро.
# Такой состав даёт одинаковый характер нагрузки на каждой цепочке.
CHAIN = ["gate", "eq8", "comp", "eq8", "eq8", "eq8", "eq8", "eq8"][:SLOTS]

# Полосы EQ8, которые реально прозрачно «дышат» на DSP: (индекс полосы, дБ)
BAND_GAIN = ((2, 2.0), (3, 3.0), (5, -2.0), (6, 1.5))


def post(path, body):
    data = json.dumps(body).encode()
    req = urllib.request.Request(BASE + path, data=data,
                                 headers={"Content-Type": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=10) as r:
            return json.loads(r.read().decode())
    except urllib.error.HTTPError as e:
        return json.loads(e.read().decode() or "{}")


def get(path):
    with urllib.request.urlopen(BASE + path, timeout=10) as r:
        return json.loads(r.read().decode())


def chain_filled(kind, ch):
    try:
        r = get("/api/slot/params?kind=%s&ch=%d&slot=0" % (kind, ch))
        return bool(r.get("ok"))
    except urllib.error.HTTPError:
        return False


def fill_chain(kind, ch):
    if chain_filled(kind, ch):
        return 0
    n = 0
    for t in CHAIN:
        if post("/api/slot/add", {"ch": ch, "type": t, "kind": kind}).get("ok"):
            n += 1
    return n


def set_eq_gains(kind, ch):
    """Полосы GAIN на всех EQ8-слотах цепочки (slot * (band * 6 + 1))."""
    n = 0
    for si in range(len(CHAIN)):
        if CHAIN[si] != "eq8":
            continue
        for band, g in BAND_GAIN:
            if post("/api/slot/param", {"ch": ch, "slot": si, "kind": kind,
                                        "param": band * 6 + 1, "value": g}).get("ok"):
                n += 1
    return n


def main():
    watch = "--watch" in sys.argv
    st = get("/api/status")
    if not st.get("running"):
        print("движок не запущен")
        return 1

    t0 = time.time()

    # --- каналы ---
    stt = get("/api/state")
    need = CHANNELS - len(stt["strips"])
    for i in range(need):
        post("/api/strip/add", {"name": "CH %d" % (len(stt["strips"]) + i + 1),
                                "input": (len(stt["strips"]) + i) % 18})
    for c in range(CHANNELS):
        fill_chain("strip", c)
        set_eq_gains("strip", c)
    print("каналы готовы (%.1fs)" % (time.time() - t0))

    # --- шины ---
    stt = get("/api/state")
    for _ in range(max(0, BUSES - len(stt["buses"]))):
        post("/api/bus/add", {})
    for b in range(BUSES):
        fill_chain("bus", b)
        set_eq_gains("bus", b)
        post("/api/param", {"target": "bus", "ch": b, "param": "faderDb", "value": -6.0})
    print("шины готовы (%.1fs)" % (time.time() - t0))

    # Маршрут: каналы → группы (по 1-2 на шину)
    per = max(1, (CHANNELS + BUSES - 1) // BUSES)
    for c in range(CHANNELS):
        post("/api/route", {"strip": c, "group": min(c // per, BUSES - 1)})

    # --- AUX ---
    stt = get("/api/state")
    for _ in range(max(0, AUXES - len(stt["auxes"]))):
        post("/api/aux/add", {})
    for a in range(AUXES):
        fill_chain("aux", a)
        set_eq_gains("aux", a)
    for c in range(CHANNELS):
        post("/api/route", {"strip": c, "aux": c % AUXES, "level_db": -12.0})
    print("aux готово (%.1fs)" % (time.time() - t0))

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
    print("fx готово (%.1fs)" % (time.time() - t0))

    # --- мастер ---
    fill_chain("master", 0)
    set_eq_gains("master", 0)

    # --- сайдчейны ---
    post("/api/slot/sidechain", {"kind": "strip", "ch": 1, "slot": 2,
                                 "enabled": True, "source": 0, "key_mode": 0})
    if BUSES > 1:
        post("/api/slot/sidechain", {"kind": "bus", "ch": 0, "slot": 2,
                                     "enabled": True, "source": 1, "key_mode": 0})

    print(summary(), flush=True)
    if watch:
        while True:
            time.sleep(300)
            print("[%s] %s" % (time.strftime("%H:%M:%S"), summary()), flush=True)


def summary():
    st = get("/api/status")
    stt = get("/api/state")
    cnt = lambda l: sum(len(x.get("slots", [])) for x in l)
    s = cnt(stt["strips"]); b = cnt(stt["buses"])
    a = cnt(stt["auxes"]); f = cnt(stt["fx"])
    m = len(stt["master"]["slots"])
    return ("ch=%d bus=%d aux=%d fx=%d | slots %d+%d+%d+%d+%d=%d | "
            "proc %.1fus max %dus wake %.1fus | xruns %d | load %.1f%%" % (
                len(stt["strips"]), len(stt["buses"]), len(stt["auxes"]), len(stt["fx"]),
                s, b, a, f, m, s + b + a + f + m,
                st["avg_proc_us"], st["max_proc_us"], st["avg_wake_us"],
                st["xruns"], st["dsp_load_pct"]))


if __name__ == "__main__":
    sys.exit(main())
