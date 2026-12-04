"""Скриншот EDIT → слот 1 (EQ8) для проверки RTA и панели динамики.

Использование (движок :8080, chromium :9222):
  python3 tests/eq8_shot.py /tmp/eq8.png
"""
import base64
import json
import sys
import time
import urllib.request

import websocket


def new_tab(url):
    try:
        req = urllib.request.Request('http://127.0.0.1:9222/json/new?' + url, method='PUT')
        return json.load(urllib.request.urlopen(req, timeout=10))
    except Exception:
        return json.load(urllib.request.urlopen('http://127.0.0.1:9222/json/new?' + url, timeout=10))


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else '/tmp/eq8.png'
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
    time.sleep(3.0)

    print('ready:', js('!!document.querySelector("[data-strip-id]")'))
    js('document.querySelector("#deck [data-strip-id=\\"0\\"]")?.click()')
    time.sleep(0.4)
    js("document.querySelector('[data-mode=edit]').click()")
    time.sleep(1.5)
    print('tab:', js("""(() => {
      const t = document.querySelector('.edit-tab[data-tab="1"]');
      if (!t) return 'no tab'; t.click(); return t.textContent;
    })()"""))
    time.sleep(1.5)
    print('eq8 card:', js('!!document.querySelector(".slot-card.eq8")'))
    print('rta bins:', js('window.__rta ?? "n/a"'))

    r = send('Page.captureScreenshot', {'format': 'png'})
    open(out, 'wb').write(base64.b64decode(r['data']))
    print('saved', out)
    ws.close()


if __name__ == '__main__':
    main()
