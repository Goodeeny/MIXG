#!/usr/bin/env python3
"""MIX.G нагрузочный профиль через API.
18 каналов (генератор шума + gate/eq8/comp; EQ8 ch0 сайдчейн от ch1),
4 сабгруппы (EQ8 + comp; EQ8 сабгруппы 0 сайдчейн от сабгруппы 1),
4 FX (1,2: reverb+PEQ+comp; 3,4: delay+PEQ+comp),
6 AUX (PEQ+comp+limiter), мастер (GEQ+PEQ16+comp+limiter)."""
import json, urllib.request, time, sys

BASE = 'http://127.0.0.1:8080'

def post(path, body):
    data = json.dumps(body).encode()
    req = urllib.request.Request(BASE + path, data=data,
                                 headers={'Content-Type': 'application/json'})
    try:
        with urllib.request.urlopen(req, timeout=10) as r:
            return json.loads(r.read() or b'{}')
    except urllib.error.HTTPError as e:
        return {'ok': False, 'http': e.code, 'body': e.read().decode()[:200], 'path': path}
    except Exception as e:
        return {'ok': False, 'err': str(e), 'path': path}

def get(path):
    with urllib.request.urlopen(BASE + path, timeout=10) as r:
        return json.loads(r.read())

def slot_add(kind, ch, typ):
    return post('/api/slot/add', {'ch': ch, 'type': typ, 'kind': kind})

def slot_param(kind, ch, slot, idx, val):
    return post('/api/slot/param', {'ch': ch, 'kind': kind, 'slot': slot, 'param': idx, 'value': val})

def route(body):
    return post('/api/route', body)

def sidechain(body):
    return post('/api/slot/sidechain', body)

errors = []
def chk(r, what):
    if not r.get('ok'):
        errors.append(f'{what}: {r}')

print('=== 1. Добавляю сабгруппы (4) ===')
for i in range(4):
    chk(post('/api/bus/add', {'name': f'BUS {i+1}'}), f'bus {i}')
print('=== 2. Добавляю FX (4) ===')
for i in range(4):
    chk(post('/api/fx/add', {'name': f'FX {i+1}'}), f'fx {i}')
print('=== 3. Добавляю AUX (6) ===')
for i in range(6):
    chk(post('/api/aux/add', {'name': f'AUX {i+1}'}), f'aux {i}')

time.sleep(0.5)
st = get('/api/state')
print(f"   buses={len(st.get('buses',[]))} fx={len(st.get('fx',[]))} auxes={len(st.get('auxes',[]))} strips={len(st.get('strips',[]))}")

print('=== 4. Каналы 1..18: generator(noise) + gate + eq8 + comp ===')
for ch in range(18):
    chk(slot_add('strip', ch, 'gen'), f'gen ch{ch}')
    chk(slot_add('strip', ch, 'gate'), f'gate ch{ch}')
    chk(slot_add('strip', ch, 'eq8'), f'eq8 ch{ch}')
    chk(slot_add('strip', ch, 'comp'), f'comp ch{ch}')
    # Включить генератор: pink_on=1 (idx2), уровень pink (idx3)=0.15
    chk(slot_param('strip', ch, 0, 2, 1), f'gen pink_on ch{ch}')
    chk(slot_param('strip', ch, 0, 3, 0.12), f'gen pink_lvl ch{ch}')

print('=== 5. Сайдчейн EQ8 канала 1 (ch0) от канала 2 (ch1) ===')
# EQ8 в слоте 2 (idx2). Сайдчейн: источник ch1, включаем.
r = sidechain({'ch': 0, 'kind': 'strip', 'slot': 2, 'enabled': True,
               'source': 1, 'key_mode': 1, 'key_freq': 200, 'key_q': 0.7})
chk(r, 'sidechain eq8 ch0<-ch1')

print('=== 6. Распределение каналов по 4 сабгруппам + сенды FX/AUX ===')
for ch in range(18):
    g = ch % 4                    # каналы по кругу в 4 группы
    chk(route({'strip': ch, 'group': g}), f'group ch{ch}->{g}')
    # сенд в FX (по кругу на все 4)
    chk(route({'strip': ch, 'fx': ch % 4, 'level_db': -12}), f'fx send ch{ch}')
    # сенд в AUX (в 2 ближайших по кругу)
    chk(route({'strip': ch, 'aux': ch % 6, 'level_db': -15}), f'aux send ch{ch}')

print('=== 7. Сайдчейн EQ8 сабгруппы 1 (bus0) от сабгруппы 2 (bus1) ===')
# сабгруппа: kind=bus, ch=0. Сначала добавить на bus0 EQ8+comp.
chk(slot_add('bus', 0, 'eq8'), 'bus0 eq8')
chk(slot_add('bus', 0, 'comp'), 'bus0 comp')
r = sidechain({'ch': 0, 'kind': 'bus', 'slot': 0, 'enabled': True,
               'source': 1, 'key_mode': 1, 'key_freq': 300, 'key_q': 0.7})
chk(r, 'sidechain eq8 bus0<-bus1')

print('=== 8. Сабгруппы 2..4: EQ8 + comp ===')
for b in range(1, 4):
    chk(slot_add('bus', b, 'eq8'), f'bus{b} eq8')
    chk(slot_add('bus', b, 'comp'), f'bus{b} comp')

print('=== 9. FX: 1,2 = reverb+PEQ16+comp ; 3,4 = delay+PEQ16+comp ===')
for f in range(4):
    first = 'reverb' if f < 2 else 'delay'
    chk(slot_add('fx', f, first), f'fx{f} {first}')
    chk(slot_add('fx', f, 'lspeq16'), f'fx{f} lspeq16')
    chk(slot_add('fx', f, 'comp'), f'fx{f} comp')

print('=== 10. AUX 1..6 = PEQ16 + comp + limiter ===')
for a in range(6):
    chk(slot_add('aux', a, 'lspeq16'), f'aux{a} peq')
    chk(slot_add('aux', a, 'comp'), f'aux{a} comp')
    chk(slot_add('aux', a, 'lsplimiter'), f'aux{a} limiter')

print('=== 11. Мастер = GEQ + PEQ16 + comp + limiter ===')
chk(slot_add('master', 0, 'lspgeq32'), 'master geq')
chk(slot_add('master', 0, 'lspeq16'), 'master peq')
chk(slot_add('master', 0, 'comp'), 'master comp')
chk(slot_add('master', 0, 'lsplimiter'), 'master limiter')

print()
if errors:
    print(f'!!! ОШИБОК: {len(errors)}')
    for e in errors[:30]:
        print('  ', e)
else:
    print('Все операции OK.')
