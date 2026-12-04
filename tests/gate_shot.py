"""Скриншот экрана EDIT для канала со слотом gate.

Сценарий: MIX → нажать полосу канала 1 → EDIT.
Использование (движок на :8080, chromium с --remote-debugging-port=9222):
  python3 tests/gate_shot.py /tmp/gate.png
"""
import base64
import json
import sys
import time
import urllib.request

import websocket


def new_tab(url):
    # Новую вкладку создаём через CDP /json/new (не через UI).
    try:
        req = urllib.request.Request('http://127.0.0.1:9222/json/new?' + url, method='PUT')
        data = json.load(urllib.request.urlopen(req, timeout=10))
    except Exception:
        # Старые версии принимают GET.
        data = json.load(urllib.request.urlopen('http://127.0.0.1:9222/json/new?' + url, timeout=10))
    return data


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else '/tmp/gate.png'
    tab = new_tab('http://127.0.0.1:8080/')
    ws = websocket.create_connection(tab['webSocketDebuggerUrl'], timeout=30)
    cid = [0]

    def send(method, params=None):
        cid[0] += 1
        ws.send(json.dumps({'id': cid[0], 'method': method, 'params': params or {}}))
        while True:
            m = json.loads(ws.recv())
            if m.get('id') == cid[0]:
                return m.get('result', {})
            if m.get('method') == 'Runtime.exceptionThrown':
                print('EXC', m['params']['exceptionDetails'].get('text'))

    def js(expr):
        r = send('Runtime.evaluate', {'expression': expr, 'returnByValue': True, 'awaitPromise': True})
        return r.get('result', {}).get('value')

    send('Runtime.enable')
    send('Page.enable')
    send('Emulation.setDeviceMetricsOverride',
         {'width': 1600, 'height': 900, 'deviceScaleFactor': 1, 'mobile': False})
    time.sleep(3.0)  # приложение подключается к /api и рендерит

    print('ready:', js('!!document.querySelector("[data-strip-id]")'))
    # Выбираем канал с gate (id=0) кликом по полосе — это задаёт selected.
    js("""(() => {
      const s = document.querySelector('#deck [data-strip-id="0"], [data-strip-id="0"]');
      if (!s) return 'no strip';
      s.click();
      return 'clicked';
    })()""")
    time.sleep(0.4)
    js("document.querySelector('[data-mode=edit]').click()")
    time.sleep(1.5)

    # Переходим на вкладку «СЛОТ 1» (data-tab="1").
    print('tab:', js("""(() => {
      const t = document.querySelector('.edit-tab[data-tab="1"]');
      if (!t) return 'no tab';
      t.click();
      return t.textContent;
    })()"""))
    time.sleep(1.0)

    r = send('Page.captureScreenshot', {'format': 'png'})
    open(out, 'wb').write(base64.b64decode(r['data']))
    print('saved', out)
    ws.close()


if __name__ == '__main__':
    main()
