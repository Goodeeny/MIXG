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

def delete(path):
    req = urllib.request.Request(BASE + path, method='DELETE')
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
    import tempfile
    preset_dir = tempfile.mkdtemp(prefix='mixg-presets-')
    show_dir = tempfile.mkdtemp(prefix='mixg-shows-')
    pl_dir = tempfile.mkdtemp(prefix='mixg-playlists-')
    env = dict(os.environ, MIXG_PRESETS=preset_dir, MIXG_SHOWS=show_dir, MIXG_PLAYLISTS=pl_dir)
    proc = subprocess.Popen(
        [ENGINE, '--transport', 'alsa', '--in', 'null', '--out', 'null',
         '--in-ch', '2', '--out-ch', '2', '--period', '64', '--port', str(PORT)],
        cwd=ROOT, stdout=log, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL,
        start_new_session=True, env=env)
    fails = []
    try:
        if not wait_up():
            print('FAIL: движок не ответил на /api/status'); return 1
        # Процесс запущен без --no-start, но с устройством null: аудио-поток
        # стартует, но запросы /api/route пересобирают план только при работающем
        # RT-цикле. Если движок ещё не запущен — поднимаем его через API.
        try:
            if not get('/api/status').get('running'):
                post('/api/engine/start', {'transport': 'alsa', 'in_device': 'null',
                                           'out_device': 'null', 'rate': 48000,
                                           'period': 64, 'in_ch': 2, 'out_ch': 2})
                time.sleep(0.4)
        except Exception:
            pass

        # 1. status: числовые поля.
        st = get('/api/status')
        for k in ('xruns',):
            if k not in st: fails.append(f'status: нет {k}')

        # 2. plugins: список (natives — массив).
        pl = get('/api/plugins')
        if 'natives' not in pl or not isinstance(pl['natives'], list):
            fails.append('plugins: нет natives[]')
        natives = {n['type'] for n in pl['natives']}
        for must in ('gen', 'eq8', 'gate', 'comp', 'lsplimiter', 'dfhall', 'calfchorus'):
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

        # 7. Правило маршрутизации посылов (POST /api/route).
        #    канал → AUX/FX; сабгруппа и FX → только AUX; AUX → никуда.
        for path, body in (('/api/bus/add', {'name': 'BUS 1'}),
                           ('/api/aux/add', {'name': 'AUX 1'}),
                           ('/api/fx/add',  {'name': 'FX 1'})):
            post(path, body)
        time.sleep(0.3)

        def sends_of(kind, i):
            return get('/api/state')[kind][i].get('sends', [])

        def expect_400(body, label):
            try:
                post('/api/route', body)
                fails.append(f'route: {label} принят (ожидали 400)')
            except urllib.error.HTTPError as e:
                if e.code != 400:
                    fails.append(f'route: {label} код {e.code}, ждали 400')

        post('/api/route', {'strip': 0, 'aux': 0, 'level_db': -6, 'pre': True, 'send_pan': 0.5})
        post('/api/route', {'strip': 0, 'fx': 0, 'level_db': -12, 'send_pan': -0.25})
        post('/api/route', {'bus': 0, 'aux': 0, 'level_db': -9, 'send_pan': 0.2})
        post('/api/route', {'fx': 0, 'aux': 0, 'level_db': -15, 'send_pan': -0.5})
        st0 = sends_of('strips', 0)
        if not any(s['dest'] == 16 and abs(s['level_db'] + 6) < 1e-3 and abs(s['pan'] - 0.5) < 1e-3 for s in st0):
            fails.append(f'route: strip→aux нет в state: {st0}')
        if not any(s['dest'] == 32 and abs(s['level_db'] + 12) < 1e-3 for s in st0):
            fails.append(f'route: strip→fx нет в state: {st0}')
        if not any(s['dest'] == 16 and abs(s['level_db'] + 9) < 1e-3 and abs(s['pan'] - 0.2) < 1e-3 for s in sends_of('buses', 0)):
            fails.append(f'route: bus→aux нет в state: {sends_of("buses", 0)}')
        if not any(s['dest'] == 16 and abs(s['level_db'] + 15) < 1e-3 and abs(s['pan'] + 0.5) < 1e-3 for s in sends_of('fx', 0)):
            fails.append(f'route: fx→aux нет в state: {sends_of("fx", 0)}')
        expect_400({'bus': 0, 'fx': 0, 'level_db': -6}, 'bus→fx')
        expect_400({'fx': 0, 'fx': 0, 'level_db': -6}, 'fx→fx')
        expect_400({'bus': 0, 'send': 32, 'level_db': -6}, 'bus→send(FX)')
        # Выключение посыла (−60 дБ = «−∞»): уровень не остаётся тихим.
        post('/api/route', {'bus': 0, 'aux': 0, 'level_db': -60})
        if any(s['level_db'] > -100 for s in sends_of('buses', 0) if s['dest'] == 16):
            fails.append('route: bus→aux не выключился при -60 дБ')

        # 8. Пресеты плагина: save → изменить параметр → load → значение вернулось.
        #    Слот 0 канала 0 — нативный gen (параметр 2 уже менялся выше).
        def param_val(idx):
            ps = get('/api/slot/params?kind=strip&ch=0&slot=0').get('params', [])
            for p in ps:
                if p.get('index') == idx: return p.get('value')
            return None
        post('/api/slot/param', {'ch': 0, 'kind': 'strip', 'slot': 0, 'param': 2, 'value': 1})
        r = post('/api/presets/save', {'kind': 'strip', 'ch': 0, 'slot': 0, 'type': 'gen', 'name': 'smoke preset'})
        if not r.get('ok'): fails.append(f'presets/save: {r}')
        post('/api/slot/param', {'ch': 0, 'kind': 'strip', 'slot': 0, 'param': 2, 'value': 0})
        if param_val(2) == 1: fails.append('presets: параметр не сбросил перед load')
        plst = get('/api/presets/list?type=gen')
        if not any(p.get('name') == 'smoke preset' for p in plst.get('presets', [])):
            fails.append(f'presets/list: нет сохранённого пресета: {plst}')
        r = post('/api/presets/load', {'kind': 'strip', 'ch': 0, 'slot': 0, 'type': 'gen', 'name': 'smoke preset'})
        if not r.get('ok'): fails.append(f'presets/load: {r}')
        time.sleep(0.2)
        if param_val(2) != 1: fails.append(f'presets/load: значение не вернулось ({param_val(2)})')
        # Несовпадение типа — 400.
        try:
            post('/api/presets/load', {'kind': 'strip', 'ch': 0, 'slot': 0, 'type': 'eq8', 'name': 'smoke preset'})
            fails.append('presets/load: type mismatch принят')
        except urllib.error.HTTPError as e:
            if e.code != 400: fails.append(f'presets/load mismatch: код {e.code}, ждали 400')
        delete(f'/api/presets/remove?type=gen&name=smoke%20preset')
        plst = get('/api/presets/list?type=gen')
        if any(p.get('name') == 'smoke preset' for p in plst.get('presets', [])):
            fails.append('presets/remove: пресет остался в списке')

        # 9. Шоу/сцены: create show → save scene → изменить → recall → вернулось.
        r = post('/api/show/create', {'name': 'smoke show'})
        if not r.get('ok'): fails.append(f'show/create: {r}')
        r = post('/api/show/select', {'name': 'smoke show'})
        if not r.get('ok') or r.get('current') != 'smoke show': fails.append(f'show/select: {r}')
        # Параметр 2 слота 0 сейчас = 1 (после load пресета).
        r = post('/api/show/scene/save', {'name': 'scene A', 'layout': {'screens': []}})
        if not r.get('ok'): fails.append(f'show/scene/save: {r}')
        post('/api/slot/param', {'ch': 0, 'kind': 'strip', 'slot': 0, 'param': 2, 'value': 0})
        if param_val(2) == 1: fails.append('show: параметр не изменился перед recall')
        r = post('/api/show/scene/recall', {'name': 'scene A'})
        if not r.get('ok'): fails.append(f'show/scene/recall: {r}')
        if not isinstance(r.get('layout'), dict): fails.append(f'show/scene/recall: нет layout в ответе: {r}')
        time.sleep(0.3)
        if param_val(2) != 1: fails.append(f'show/scene/recall: значение не вернулось ({param_val(2)})')
        lst = get('/api/show/scene/list?show=smoke%20show')
        if not any(sc.get('name') == 'scene A' for sc in lst.get('scenes', [])):
            fails.append(f'show/scene/list: нет сцены: {lst}')
        if lst.get('current') != 'scene A': fails.append(f'show/scene/list: current != scene A: {lst}')
        r = post('/api/show/scene/rename', {'from': 'scene A', 'to': 'scene B'})
        if not r.get('ok'): fails.append(f'show/scene/rename: {r}')
        lst = get('/api/show/scene/list?show=smoke%20show')
        names = [sc.get('name') for sc in lst.get('scenes', [])]
        if 'scene B' not in names or 'scene A' in names: fails.append(f'show/scene/rename: список после rename {names}')
        if lst.get('current') != 'scene B': fails.append(f'show/scene/rename: current не обновлён {lst.get("current")}')
        allshows = get('/api/show/list')
        if allshows.get('current') != 'smoke show': fails.append(f'show/list: current {allshows.get("current")}')
        if not any(sh.get('name') == 'smoke show' and len(sh.get('scenes', [])) == 1 for sh in allshows.get('shows', [])):
            fails.append(f'show/list: нет шоу/сцены: {allshows}')
        delete('/api/show/scene/remove?show=smoke%20show&name=scene%20B')
        lst = get('/api/show/scene/list?show=smoke%20show')
        if any(sc.get('name') == 'scene B' for sc in lst.get('scenes', [])): fails.append('show/scene/remove: сцена осталась')
        delete('/api/show/remove?name=smoke%20show')
        if any(sh.get('name') == 'smoke show' for sh in get('/api/show/list').get('shows', [])):
            fails.append('show/remove: шоу осталось')

        # 10. Многоканальный плеер: WAV (2 канала, 1 с, 48к) → load/play/status/seek/stop.
        #     Канал стрипа 0 назначаем на виртуальный вход плеера (1000+0).
        import struct as _struct
        def _wav2(path, frames=48000, rate=48000):
            data = bytearray()
            for i in range(frames):
                l = int(0.25 * 32767 * (1 if (i // 100) % 2 else -1))
                r = -l
                data += _struct.pack('<hh', l, r)
            hdr = b'RIFF' + _struct.pack('<I', 36 + len(data)) + b'WAVE'
            hdr += b'fmt ' + _struct.pack('<IHHIIHH', 16, 1, 2, rate, rate * 4, 4, 16)
            hdr += b'data' + _struct.pack('<I', len(data))
            open(path, 'wb').write(hdr + bytes(data))
        import tempfile as _tf
        _w = os.path.join(_tf.mkdtemp(prefix='mixg-player-'), 'sine2ch.wav')
        _wav2(_w)
        r = post('/api/player/load', {'path': _w})
        if not r.get('ok') or not r.get('loaded'): fails.append(f'player/load: {r}')
        if r.get('channels') != 2 or r.get('frames') != 48000: fails.append(f'player/load: метаданные {r}')
        post('/api/entity/update', {'kind': 'strip', 'ch': 0, 'input': 1000})
        r = post('/api/player/play', {})
        if not r.get('playing'): fails.append(f'player/play: {r}')
        time.sleep(0.35)
        st2 = get('/api/player/status')
        if st2.get('position', 0) <= 0: fails.append(f'player/status: позиция не растёт {st2}')
        r = post('/api/player/seek', {'frame': 1000})
        if r.get('position') != 1000: fails.append(f'player/seek: {r}')
        r = post('/api/player/loop', {'on': True})
        if not r.get('loop'): fails.append(f'player/loop: {r}')
        r = post('/api/player/stop', {})
        if r.get('playing') or r.get('position') != 0: fails.append(f'player/stop: {r}')
        # Пустой путь / несуществующий файл — 400.
        try:
            post('/api/player/load', {'path': '/nonexistent/nope.wav'})
            fails.append('player/load: несуществующий файл принят')
        except urllib.error.HTTPError as e:
            if e.code != 400: fails.append(f'player/load bad: код {e.code}, ждали 400')
        # waveform: после загрузки файла есть пики по каналам.
        wf = get('/api/player/waveform')
        if wf.get('bins') != 512 or wf.get('channels') != 2: fails.append(f'player/waveform: мета {wf.get("bins")}/{wf.get("channels")}')
        pk = wf.get('peaks') or []
        if len(pk) != 2 or len(pk[0]) != 512 or max(pk[0]) < 0.1: fails.append('player/waveform: нет пиков')
        # Плейлисты: create → add (грузит трек) → get → load_from_playlist → remove_track → rename → remove.
        r = post('/api/playlist/create', {'name': 'smoke list'})
        if not r.get('ok'): fails.append(f'playlist/create: {r}')
        r = post('/api/playlist/add', {'name': 'smoke list', 'path': _w})
        if not r.get('ok'): fails.append(f'playlist/add: {r}')
        post('/api/playlist/add', {'name': 'smoke list', 'path': _w, 'title': 'second'})
        g = get('/api/playlist/get?name=smoke%20list')
        if len(g.get('tracks', [])) != 2 or g['tracks'][1].get('title') != 'second': fails.append(f'playlist/get: {g}')
        r = post('/api/player/load_from_playlist', {'name': 'smoke list', 'index': 1})
        if not r.get('loaded') or r.get('frames') != 48000: fails.append(f'player/load_from_playlist: {r}')
        post('/api/playlist/select', {'name': 'smoke list'})
        if get('/api/playlist/list').get('current') != 'smoke list': fails.append('playlist/select: current не изменился')
        r = post('/api/playlist/move_track', {'name': 'smoke list', 'from': 1, 'to': 0})
        if not r.get('ok'): fails.append(f'playlist/move_track: {r}')
        g = get('/api/playlist/get?name=smoke%20list')
        if g['tracks'][0].get('title') != 'second': fails.append(f'playlist/move_track: порядок {g["tracks"]}')
        r = post('/api/playlist/remove_track', {'name': 'smoke list', 'index': 0})
        if not r.get('ok'): fails.append(f'playlist/remove_track: {r}')
        r = post('/api/playlist/rename', {'from': 'smoke list', 'to': 'smoke list 2'})
        if not r.get('ok'): fails.append(f'playlist/rename: {r}')
        if not any(i.get('name') == 'smoke list 2' for i in get('/api/playlist/list').get('items', [])):
            fails.append('playlist/rename: новый список не найден')
        delete('/api/playlist/remove?name=smoke%20list%202')
        if any(i.get('name') == 'smoke list 2' for i in get('/api/playlist/list').get('items', [])):
            fails.append('playlist/remove: список остался')

        post('/api/player/unload', {})
        post('/api/entity/update', {'kind': 'strip', 'ch': 0, 'input': -1})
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
