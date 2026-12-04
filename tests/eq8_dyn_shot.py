"""Выбрать динамическую полосу EQ8 (точка D) и снять скриншот.

Ищем точку D по её тексту невозможно — canvas. Поэтому пробуем кликать
по сетке позиций вокруг 2 кГц, пока панель не покажет «Bell» (dyn type).
"""
import base64
import json
import sys
import time
import urllib.request

import websocket


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else '/tmp/eq8dyn.png'
    data = json.load(urllib.request.urlopen('http://127.0.0.1:9222/json'))
    ws_url = next(t['webSocketDebuggerUrl'] for t in data
                  if t.get('type') == 'page' and '127.0.0.1:8080' in t.get('url', ''))
    ws = websocket.create_connection(ws_url, timeout=30)
    cid = [0]

    def send(method, params=None):
        cid[0] += 1
        ws.send(json.dumps({'id': cid[0], 'method': method, 'params': params or {}}))
        while True:
            m = json.loads(ws.recv())
            if m.get('id') == cid[0]:
                return m.get('result', {})

    def js(expr):
        r = send('Runtime.evaluate', {'expression': expr, 'returnByValue': True})
        return r.get('result', {}).get('value')

    # Кликаем по всему ряду около 2 кГц с шагом 4 px, пока select не станет Bell.
    res = js(r"""(() => {
      const cv = document.querySelector('.eq-cv');
      if (!cv) return 'no canvas';
      const r = cv.getBoundingClientRect();
      const padL = 30, plotW = r.width - padL;
      const x2k = r.left + padL + Math.log10(2000/20) / Math.log10(20000/20) * plotW;
      const y0 = r.top + (r.height - 16) / 2;
      const opts = () => [...document.querySelectorAll('.eq-select')].map(s => s.value);
      for (let dx = -60; dx <= 60; dx += 3) {
        for (const dy of [-8, -4, 0, 4, 8]) {
          const x = x2k + dx, y = y0 + dy;
          cv.dispatchEvent(new PointerEvent('pointerdown', {bubbles:true, clientX:x, clientY:y, pointerId:1, button:0}));
          cv.dispatchEvent(new PointerEvent('pointerup',   {bubbles:true, clientX:x, clientY:y, pointerId:1, button:0}));
          const sels = [...document.querySelectorAll('.eq-select')];
          // У динамики есть отдельный select с типом Bell/Low Shelf/…
          if (sels.some(s => s.classList.contains('eq-select') && s.options.length === 6)) {
            return 'found at dx=' + dx + ' dy=' + dy;
          }
        }
      }
      return 'not found';
    })()""")
    print(res)
    time.sleep(1.0)
    print('selects:', js('[...document.querySelectorAll(".eq-select")].map(s=>s.options.length)'))

    r = send('Page.captureScreenshot', {'format': 'png'})
    open(out, 'wb').write(base64.b64decode(r['data']))
    print('saved', out)
    ws.close()


if __name__ == '__main__':
    main()
