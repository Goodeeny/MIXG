#!/usr/bin/env python3
"""Развести EQ8-подъёмы, чтобы нагрузочный стенд не перегружал звук.

Проблема: 5 EQ8 последовательно × одинаковый подъём +2/+3 дБ на 1 кГц =
+18 дБ на полосе. С микрофона это клип на мастере.

Решение: реальные подъёмы ставим только в ПЕРВЫЙ EQ8 каждой цепочки.
Остальные EQ8 — в ноль (каскад всё равно считается: DSP-нагрузка та же,
но уровень не растёт).

Применяется ко всем цепочкам: strips, buses, auxes, fx, master.
"""
import json
import urllib.request
import urllib.error

BASE = "http://localhost:8080"
EQ_GAINS = ((2, 2.0), (3, 3.0), (5, -2.0), (6, 1.5))


def post(path, body):
    data = json.dumps(body).encode()
    req = urllib.request.Request(BASE + path, data=data,
                                 headers={"Content-Type": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=10) as r:
            return json.loads(r.read().decode())
    except urllib.error.HTTPError:
        return {}


def get(path):
    with urllib.request.urlopen(BASE + path, timeout=10) as r:
        return json.loads(r.read().decode())


def process_chain(kind, ch, slots):
    """Первый EQ8 — с подъёмами, остальные — в ноль."""
    first_eq = None
    for i, sl in enumerate(slots):
        if sl["type"] == "eq8":
            first_eq = i
            break
    if first_eq is None:
        return
    for i, sl in enumerate(slots):
        if sl["type"] != "eq8" or i == first_eq:
            continue
        for band in range(8):
            post("/api/slot/param", {"ch": ch, "slot": i, "kind": kind,
                                     "param": band * 6 + 1, "value": 0.0})


def main():
    stt = get("/api/state")
    n = 0
    for s in stt["strips"]:
        process_chain("strip", s["id"], s["slots"]); n += 1
    for b in stt["buses"]:
        process_chain("bus", b["id"], b["slots"]); n += 1
    for a in stt["auxes"]:
        process_chain("aux", a["id"], a["slots"]); n += 1
    for f in stt["fx"]:
        process_chain("fx", f["id"], f["slots"]); n += 1
    process_chain("master", 0, stt["master"]["slots"]); n += 1

    # Мастер-фейдер и лимитер на безопасный уровень.
    post("/api/param", {"target": "master", "param": "gainDb", "value": 0.0})

    st = get("/api/status")
    mt = get("/api/meters")
    m = mt["master"]
    print("обработано цепочек:", n)
    print("master L/R %6.1f/%6.1f dB  clip=%s | xruns %d | proc %.0f us" % (
        m["dbL"], m["dbR"], m["clip"], st["xruns"], st["avg_proc_us"]))


if __name__ == "__main__":
    main()
