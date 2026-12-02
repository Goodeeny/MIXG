import base64, json, sys, time, urllib.request
import websocket

data = json.load(urllib.request.urlopen('http://127.0.0.1:9222/json'))
ws_url = next(t['webSocketDebuggerUrl'] for t in data if t.get('type') == 'page' and 'index.html' in t.get('url',''))
ws = websocket.create_connection(ws_url, timeout=20)
cid = [0]
def send(method, params=None):
    cid[0] += 1
    ws.send(json.dumps({'id': cid[0], 'method': method, 'params': params or {}}))
    while True:
        m = json.loads(ws.recv())
        if m.get('id') == cid[0]:
            return m.get('result', {})
send('Runtime.enable')
send('Emulation.setDeviceMetricsOverride', {'width':1600,'height':900,'deviceScaleFactor':1,'mobile':False})
send('Runtime.evaluate', {'expression': "document.querySelector('[data-mode=edit]').click()"})
time.sleep(1.5)
r = send('Page.captureScreenshot', {'format':'png'})
open(sys.argv[1] if len(sys.argv)>1 else '/tmp/shot.png','wb').write(base64.b64decode(r['data']))
print('saved')
ws.close()
