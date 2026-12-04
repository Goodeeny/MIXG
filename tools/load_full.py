#!/usr/bin/env python3
"""MIX.G — нагрузочный стенд «как у оператора» (18 каналов XR18).

Что навешивается (идемпотентно, повторный запуск ничего не дублирует):

  каналы 0..17   → gate + eq8(non-zero bands) + comp, каждый → своя группа
  группы (8)     → eq8 + comp, в мастер, фейдер −6
  AUX (8)        → gate + eq8 + comp; с каждого канала посыл −12
  FX (4)         → delay + eq8; с каждого канала посыл −15, фейдер −9
  мастер         → eq8 + comp
  сайдчейн       → comp канала 1 слушает канал 0 (kick→bass);
                   comp шины 0 слушает шину 1 (bus→bus)

Мастер оставляем без экстренного клипа (limiter_thresh = 0 → жёсткий
clamp на ±1). Чтобы нагрузки было много, но мастера не замусорить шумом —
фейдеры групп/FX опущены.

Использование:
    python3 tools/load_full.py           # навесить и напечатать сводку
    python3 tools/load_full.py --watch   # то же + печать сводки каждые 5 мин
"""
import json
import sys
import time
import urllib.request
import urllib.error

BASE = "http://localhost:8080"
CHANNELS = 18
BANDS_GAIN = ((2, 2.0), (3, 3.0), (5, -2.0), (6, 1.5))  # (полоса, дБ)


def post(path, body):
    data = json.dumps(body).encode()
    req = urllib.request.Request(BASE + path, data=data,
                                 headers={"Content-Type": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=5) as r:
            return json.loads(r.read().decode())
    except urllib.error.HTTPError as e:
        return json.loads(e.read().decode() or "{}")


def get(path):
    with urllib.request.urlopen(BASE + path, timeout=5) as r:
        return json.loads(r.read().decode())


def chain_has(kind, ch, nslots):
    """Устарело: оставлено для совместимости вызовов. См. chain_filled()."""
    return nslots


def add_slots_if_empty(kind, ch, types):
    """Добавить слоты, если цепочка пуста. Возвращает True если добавляли."""
    # Пробуем добавить первый; API отвечает ошибкой, если лимит/нет типа.
    res = post("/api/slot/add", {"ch": ch, "type": types[0], "kind": kind})
    if not res.get("ok"):
        return False
    for t in types[1:]:
        post("/api/slot/add", {"ch": ch, "type": t, "kind": kind})
    return True


def chain_filled(kind, ch):
    """Занята ли цепочка: GET /api/slot/params отдаёт ошибку, если слот 0 пуст."""
    try:
        r = get("/api/slot/params?kind=%s&ch=%d&slot=0" % (kind, ch))
        return bool(r.get("ok"))
    except urllib.error.HTTPError:
        return False


def fill_chain(kind, ch, types):
    """Добавить слоты только если цепочка пуста."""
    if chain_filled(kind, ch):
        return False
    return add_slots_if_empty(kind, ch, types)


def main():
    watch = "--watch" in sys.argv
    st = get("/api/status")
    if not st.get("running"):
        print("движок не запущен — сначала запустите mixg")
        return 1

    # --- каналы: gate + eq8 + comp ---------------------------------
    for ch in range(CHANNELS):
        fill_chain("strip", ch, ["gate", "eq8", "comp"])
        # ненулевые полосы → реальная DSP-работа, как у оператора
        for band, g in BANDS_GAIN:
            post("/api/slot/param", {"ch": ch, "slot": 1, "kind": "strip",
                                     "param": band * 6 + 1, "value": g})

    # --- сабгруппы (8) ----------------------------------------------
    stt = get("/api/state")
    for _ in range(max(0, 8 - len(stt["buses"]))):
        post("/api/bus/add", {})
    stt = get("/api/state")
    busN = len(stt["buses"])
    per = max(1, (CHANNELS + busN - 1) // busN)
    for ch in range(CHANNELS):
        post("/api/route", {"strip": ch, "group": min(ch // per, busN - 1)})
    for b in range(busN):
        fill_chain("bus", b, ["eq8", "comp"])
        post("/api/param", {"target": "bus", "ch": b, "param": "faderDb", "value": -6.0})

    # --- AUX (8) ----------------------------------------------------
    stt = get("/api/state")
    for _ in range(max(0, 8 - len(stt["auxes"]))):
        post("/api/aux/add", {})
    stt = get("/api/state")
    for a in range(len(stt["auxes"])):
        fill_chain("aux", a, ["gate", "eq8", "comp"])
    for ch in range(CHANNELS):
        post("/api/route", {"strip": ch, "aux": ch % 8, "level_db": -12.0})

    # --- FX (4) -----------------------------------------------------
    stt = get("/api/state")
    for _ in range(max(0, 4 - len(stt["fx"]))):
        post("/api/fx/add", {})
    stt = get("/api/state")
    for f in range(len(stt["fx"])):
        fill_chain("fx", f, ["delay", "eq8"])
        post("/api/param", {"target": "fx", "ch": f, "param": "faderDb", "value": -9.0})
    for ch in range(CHANNELS):
        post("/api/route", {"strip": ch, "fx": ch % 4, "level_db": -15.0})

    # --- мастер -----------------------------------------------------
    fill_chain("master", 0, ["eq8", "comp"])

    # --- сайдчейны --------------------------------------------------
    # kick(ch0) → comp баса(ch1)
    post("/api/slot/sidechain", {"kind": "strip", "ch": 1, "slot": 2,
                                 "enabled": True, "source": 0, "key_mode": 0})
    # шина 0 слушает шину 1
    if busN > 1:
        post("/api/slot/sidechain", {"kind": "bus", "ch": 0, "slot": 1,
                                     "enabled": True, "source": 1, "key_mode": 0})

    print(summary())
    if watch:
        while True:
            time.sleep(300)
            print("[%s] %s" % (time.strftime("%H:%M:%S"), summary()), flush=True)


def summary():
    st = get("/api/status")
    stt = get("/api/state")
    ch = sum(1 for _ in stt["strips"]) * 3           # gate+eq8+comp на канал
    bs = len(stt["buses"]) * 2
    ax = len(stt["auxes"]) * 3
    fx = len(stt["fx"]) * 2
    ms = 2
    return ("channels=%d buses=%d aux=%d fx=%d | ~slots ch=%d bus=%d aux=%d fx=%d master=%d "
            "total=%d | xruns=%d avg=%.1fus max=%sus load=%.1f%%" % (
                len(stt["strips"]), len(stt["buses"]), len(stt["auxes"]), len(stt["fx"]),
                ch, bs, ax, fx, ms, ch + bs + ax + fx + ms,
                st["xruns"], st["avg_proc_us"], st["max_proc_us"], st["dsp_load_pct"]))


if __name__ == "__main__":
    sys.exit(main())
