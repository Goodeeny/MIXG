import json, sys, time, urllib.request

def get(p):
    with urllib.request.urlopen("http://localhost:8080" + p, timeout=3) as r:
        return json.loads(r.read().decode())

print("=== 6 секунд наблюдения ===")
for i in range(6):
    st = get("/api/status")
    mt = get("/api/meters")
    pk = st["input_peaks"][:3]
    m = mt["master"]
    print("t=%ds  вход %s  master L/R %6.1f/%6.1f  clip=%s" % (
        i, [round(x, 4) for x in pk], m["dbL"], m["dbR"], m["clip"]))
    time.sleep(1)

st = get("/api/state")
print()
print("=== фейдеры/уровни ===")
for s in st["strips"][:4]:
    print("ch%d input=%s fader=%+.1f trim=%+.1f main=%s mute=%s slots=%d" % (
        s["id"], s["input"], s["fader_db"], s["trim_db"], s["main"], s["mute"],
        len(s["slots"])))
print("master gain=%+.1f limiter=%s" % (st["master"]["gain_db"], st["master"]["limiter_db"]))
print()
print("=== FX / AUX уровни (их прибавляет мастер) ===")
for f in st["fx"]:
    print("fx%d fader=%+.1f to_master=%s" % (f["id"], f["fader_db"], f["to_master"]))
for a in st["auxes"][:4]:
    print("aux%d fader=%+.1f to_master=%s" % (a["id"], a["fader_db"], a["to_master"]))
