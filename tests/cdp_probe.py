"""CDP-проба: кликает элемент на странице и собирает исключения/логи.

Запуск (движок на :8080, chromium с --remote-debugging-port=9222):
  python3 tests/cdp_probe.py "document.querySelector('[data-mode=edit]').click()"

Полезна при отладке UI: видно Uncaught-исключения, которые не попадают
в --dump-dom (он показывает состояние DOM, а не консоль).
"""
import json
import sys
import time
import urllib.request

import websocket


def page_ws():
    data = json.load(urllib.request.urlopen('http://127.0.0.1:9222/json'))
    for t in data:
        if t.get('type') == 'page' and 'index.html' in t.get('url', ''):
            return t['webSocketDebuggerUrl']
    raise SystemExit('нет открытой страницы index.html на :9222')


def main():
    expr = sys.argv[1] if len(sys.argv) > 1 else 'null'
    ws = websocket.create_connection(page_ws(), timeout=15)
    cid = [0]
    logs = []

    def send(method, params=None):
        cid[0] += 1
        ws.send(json.dumps({'id': cid[0], 'method': method, 'params': params or {}}))
        while True:
            m = json.loads(ws.recv())
            if m.get('id') == cid[0]:
                return m.get('result', {})
            note(m, logs)

    send('Runtime.enable')
    send('Log.enable')
    time.sleep(1.0)
    r = send('Runtime.evaluate', {'expression': expr, 'returnByValue': True, 'awaitPromise': True})
    print('eval:', r.get('result', {}).get('value'))
    time.sleep(1.2)
    # Дренаж: дочитываем события, пришедшие после eval.
    ws.settimeout(0.3)
    try:
        while True:
            note(json.loads(ws.recv()), logs)
    except websocket.WebSocketTimeoutException:
        pass
    print('--- logs ---')
    print('\n'.join(logs) if logs else '(пусто)')
    ws.close()


def note(m, logs):
    meth = m.get('method')
    if meth == 'Runtime.exceptionThrown':
        d = m['params']['exceptionDetails']
        txt = d.get('exception', {}).get('description') or d.get('text')
        logs.append('EXC: ' + txt)
    elif meth == 'Runtime.consoleAPICalled' and m['params'].get('type') in ('error', 'warning'):
        args = m['params']['args']
        logs.append('LOG: ' + ' '.join(str(a.get('value', a.get('description', ''))) for a in args))
    elif meth == 'Log.entryAdded':
        e = m['params']['entry']
        logs.append(f"{e.get('level')}: {e.get('text')}")


if __name__ == '__main__':
    main()
