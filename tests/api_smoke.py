#!/usr/bin/env python3
# MIX.G — smoke-тест HTTP API: поднимает движок на null-I/O (свободный порт),
# дёргает ключевые эндпоинты и проверяет форму ответа. Ловит регрессии роутов,
# которые иначе видит только ручной прогон.
#
# Не зависит от звуковой карты: --in null --out null.
import json, os, socket, subprocess, sys, time, urllib.request, signal

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))
ENGINE = os.environ.get('MIXG_ENGINE', os.path.join(ROOT, 'build', 'mixg'))

def free_port():
    s = socket.socket(); s.bind(('127.0.0.1', 0)); p = s.getsockname()[1]; s.close(); return p

PORT = free_port()
BASE = f'http://127.0.0.1:{PORT}'

def get(path):
    return json.load(urllib.request.urlopen(BASE + path, timeout=5))

def post(path, obj):
    req = urllib.request.Request(BASE + path, data=json.dumps(obj).encode(),
                                 headers={'Content-Type': 'application/json'})
    return json.load(urllib.request.urlopen(req, timeout=8))

def wait_up(timeout=8.0):
    t0 = time.time()
    while time.time() - t0 < timeout:
        try:
            get('/api/status'); return True
        except Exception:
            time.sleep(0.15)
    return False

def main():
    if not os.path.exists(ENGINE):
        print(f'SKIP: нет {ENGINE}'); return 0
    log = open('/tmp/mixg_api_smoke.log', 'w')
    proc = subprocess.Popen(
        [ENGINE, '--transport', 'alsa', '--in', 'null', '--out', 'null',
         '--in-ch', '2', '--out-ch', '2', '--period', '64', '--port', str(PORT)],
        cwd=ROOT, stdout=log, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL,
        start_new_session=True)
    fails = []
    try:
        if not wait_up():
            print('FAIL: движок не ответил на /api/status'); return 1

        # 1. status: числовые поля.
        st = get('/api/status')
        for k in ('xruns',):
            if k not in st: fails.append(f'status: нет {k}')

        # 2. plugins: список (natives — массив).
        pl = get('/api/plugins')
        if 'natives' not in pl or not isinstance(pl['natives'], list):
            fails.append('plugins: нет natives[]')
        natives = {n['type'] for n in pl['natives']}
        for must in ('gen', 'eq8', 'gate', 'comp', 'lspgate', 'dfhall', 'calfchorus'):
            if must not in natives: fails.append(f'plugins: нет натива {must}')

        # 3. state: есть strips/buses/master (модель стартует ПУСТОЙ).
        stt = get('/api/state')
        for k in ('strips', 'buses', 'master'):
            if k not in stt: fails.append(f'state: нет {k}')

        # Модель пустая (0 каналов) — создаём канал для последующих тестов.
        r = post('/api/strip/add', {'name': 'CH 1'})
        if not r.get('ok'): fails.append(f'strip/add: {r}')
        time.sleep(0.2)

        # 4. slot add + params + param + meters + state.
        r = post('/api/slot/add', {'ch': 0, 'type': 'gen', 'kind': 'strip', 'slot': 0})
        if not r.get('ok'): fails.append(f'slot/add: {r}')
        time.sleep(0.3)
        params = get('/api/slot/params?kind=strip&ch=0&slot=0').get('params', [])
        if not params: fails.append('slot/params: пусто')
        else:
            if not all(p.get('id') == p.get('index') for p in params):
                fails.append('slot/params: id != index у натива')
        r = post('/api/slot/param', {'ch': 0, 'kind': 'strip', 'slot': 0, 'param': 2, 'value': 1})
        if not r.get('ok'): fails.append(f'slot/param: {r}')
        m = get('/api/slot/meters?kind=strip&ch=0&slot=0')
        if 'meters' not in m: fails.append('slot/meters: нет meters[]')

        # 5. негативные: неизвестный kernel → 400.
        try:
            r = post('/api/slot/add', {'ch': 0, 'type': '__nope__', 'kind': 'strip', 'slot': 1})
            fails.append('slot/add: неизвестный тип принят (ожидали 400)')
        except urllib.error.HTTPError as e:
            if e.code != 400: fails.append(f'slot/add bad type: код {e.code}, ждали 400')

        # 6. xruns не растут на null.
        time.sleep(0.4)
        xr = get('/api/status').get('xruns', -1)
        if xr != 0: fails.append(f'xruns != 0 на null ({xr})')
    finally:
        try: os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
        except Exception: pass
        log.close()

    if fails:
        print('API SMOKE FAIL:')
        for f in fails: print('  -', f)
        return 1
    print('API SMOKE OK')
    return 0

if __name__ == '__main__':
    sys.exit(main())
