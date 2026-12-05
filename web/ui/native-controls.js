/* ==========================================================================
   MIX.G — общие элементы нативных плагинов (EQ8, Gate, Comp…).

   Взято из livemixer, но в виде ES-модуля без глобальных зависимостей:
     makeKnob        — круговой кноб с подписью/значением и перетаскиванием;
     startSlotMeters — опрос /api/slot/meters (живые графики);
     canvasDpr       — подготовка canvas к HiDPI;
     dbToFrac        — шкала дБ для вертикальных полос.

   Модуль не знает про движок — только api.
   ========================================================================== */

import { api } from './api-client.js';

export const el = (tag, cls, html) => {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  if (html != null) e.innerHTML = html;
  return e;
};

/* ---------- Кноб ----------
   opts: { min, max, value, label, unit, log, size, onChange(v) }
   Возвращает DOM-элемент с методами getValue()/setValue(v)/setStep(s). */
export function makeKnob({ min, max, value, label = '', unit = '', log = false,
                           size = 64, onChange } = {}) {
  let v = Number.isFinite(value) ? value : min;
  let step = 0;
  const toFrac = (x) => log
    ? Math.log(Math.max(1e-6, x) / min) / Math.log(max / min)
    : (x - min) / (max - min);
  const fromFrac = (f) => log
    ? min * Math.pow(max / min, f)
    : min + f * (max - min);

  const root = el('div', 'nk');
  root.style.width = size + 'px';
  const cv = el('canvas', 'nk-cv');
  const dpr = Math.max(1, window.devicePixelRatio || 1);
  cv.width = size * dpr; cv.height = size * dpr;
  cv.style.width = size + 'px'; cv.style.height = size + 'px';
  const lbl = el('div', 'nk-lbl', label);
  const valEl = el('div', 'nk-val');
  root.append(cv, lbl, valEl);

  const g = cv.getContext('2d');
  const fmt = (x) => {
    const abs = Math.abs(x);
    const s = abs >= 1000 ? Math.round(x).toString()
            : abs >= 100 ? x.toFixed(0)
            : abs >= 10 ? x.toFixed(1)
            : x.toFixed(2);
    return s + (unit ? ' ' + unit : '');
  };
  const q = (x) => step ? Math.round(x / step) * step : x;

  const draw = () => {
    g.setTransform(dpr, 0, 0, dpr, 0, 0);
    g.clearRect(0, 0, size, size);
    const cx = size / 2, cy = size / 2, R = size / 2 - 4;
    const a0 = Math.PI * 0.75, a1 = Math.PI * 2.25;
    const f = Math.max(0, Math.min(1, toFrac(v)));
    const ang = a0 + (a1 - a0) * f, mid = (a0 + a1) / 2;
    g.beginPath(); g.arc(cx, cy, R, a0, a1);
    g.strokeStyle = '#14161b'; g.lineWidth = 4; g.lineCap = 'round'; g.stroke();
    g.beginPath(); g.arc(cx, cy, R, Math.min(mid, ang), Math.max(mid, ang));
    g.strokeStyle = getComputedStyle(document.documentElement)
      .getPropertyValue('--a2').trim() || '#4fc3f7';
    g.lineWidth = 4; g.stroke();
    const body = g.createRadialGradient(cx - R * .3, cy - R * .35, 1, cx, cy, R * .75);
    body.addColorStop(0, '#3c4250'); body.addColorStop(.5, '#242731'); body.addColorStop(1, '#13151a');
    g.beginPath(); g.arc(cx, cy, R - 7, 0, 7); g.fillStyle = body; g.fill();
    const ix = cx + Math.cos(ang) * (R - 14), iy = cy + Math.sin(ang) * (R - 14);
    g.beginPath(); g.moveTo(cx, cy); g.lineTo(ix, iy);
    g.strokeStyle = '#dfe6ee'; g.lineWidth = 2; g.stroke();
    valEl.textContent = fmt(v);
  };

  let drag = null;
  const onMove = (e) => {
    if (!drag || (drag.id !== undefined && e.pointerId !== undefined && e.pointerId !== drag.id)) return;
    const f = Math.max(0, Math.min(1, drag.f + (drag.y - e.clientY) / 160));
    v = q(fromFrac(f)); draw(); onChange?.(v);
  };
  const onUp = () => {
    if (!drag) return; drag = null;
    window.removeEventListener('pointermove', onMove);
    window.removeEventListener('pointerup', onUp);
    window.removeEventListener('pointercancel', onUp);
  };
  cv.addEventListener('pointerdown', e => {
    if (e.button !== 0 && e.button !== undefined) return;
    e.preventDefault();
    drag = { y: e.clientY, f: toFrac(v), id: e.pointerId };
    window.addEventListener('pointermove', onMove);
    window.addEventListener('pointerup', onUp);
    window.addEventListener('pointercancel', onUp);
  });
  cv.addEventListener('dblclick', () => { v = q(fromFrac(0.5)); draw(); onChange?.(v); });

  draw();
  root.getValue = () => v;
  root.setValue = (x) => { v = x; draw(); };
  root.setStep = (s) => { step = s; };
  return root;
}

/* ---------- Опрос метов слота ----------
   cb(meters[]) вызывается ~15 раз/с. Возвращает stop().
   Останавливается сам, когда host отвязан от DOM. */
export function startSlotMeters(kind, ch, slot, host, cb, intervalMs = 66) {
  let alive = true, timer = null;
  const tick = async () => {
    if (!alive) return;
    if (host && !host.isConnected) { alive = false; return; }
    try {
      const r = await api.slotMeters(kind, ch, slot);
      if (alive && r?.meters) cb(r.meters);
    } catch { /* движок выключен — пропускаем кадр */ }
    if (alive) timer = setTimeout(tick, intervalMs);
  };
  tick();
  return () => { alive = false; clearTimeout(timer); };
}

/* ---------- Спектр (RTA) ----------
   Опрос /api/spectrum. scope='master' — мастер-выход; scope='eq' с
   kind/ch/slot — сигнал ПОСЛЕ этого слота (спектр эквалайзера).

   Возвращает функцию остановки. cb({db, low, high}). */
export function startSpectrum(host, cb, intervalMs = 66, target = null) {
  let alive = true, timer = null;
  // target: {kind, ch, slot} — тап после слота; null — мастер.
  const qs = target
    ? `scope=eq&kind=${encodeURIComponent(target.kind)}&ch=${target.ch}&slot=${target.slot}`
    : 'scope=master';
  const tick = async () => {
    if (!alive) return;
    if (host && !host.isConnected) { alive = false; return; }
    try {
      const r = await api.spectrumAt(qs);
      if (alive && r?.ok && Array.isArray(r.db)) {
        cb({ db: r.db, low: r.low_hz, high: r.high_hz, scope: r.scope });
      }
    } catch { /* анализатор не готов / движок выключен */ }
    if (alive) timer = setTimeout(tick, Math.max(66, intervalMs));
  };
  tick();
  return () => { alive = false; clearTimeout(timer); };
}

/* ---------- Canvas / шкала ---------- */
export function canvasDpr(cv) {
  const dpr = Math.max(1, window.devicePixelRatio || 1);
  const w = cv.clientWidth || 600, h = cv.clientHeight || 280;
  if (cv.width !== Math.round(w * dpr) || cv.height !== Math.round(h * dpr)) {
    cv.width = Math.round(w * dpr); cv.height = Math.round(h * dpr);
  }
  cv.getContext('2d').setTransform(dpr, 0, 0, dpr, 0, 0);
  return { w, h, ctx: cv.getContext('2d') };
}

export const dB_MIN = -80, dB_MAX = 0;
export const dbToFrac = (db) => (Math.max(dB_MIN, Math.min(dB_MAX, db)) - dB_MIN) / (dB_MAX - dB_MIN);
