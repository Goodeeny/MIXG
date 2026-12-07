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
import { subscribeMeterFrames } from './meter-frames.js';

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
                           size = KNOB_SIZE, onChange, hint = '', format = null } = {}) {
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
  const fmt = format || ((x) => {
    const abs = Math.abs(x);
    const s = abs >= 1000 ? Math.round(x).toString()
            : abs >= 100 ? x.toFixed(0)
            : abs >= 10 ? x.toFixed(1)
            : x.toFixed(2);
    return s + (unit ? ' ' + unit : '');
  });
  const q = (x) => step ? Math.round(x / step) * step : x;

  const draw = () => {
    g.setTransform(dpr, 0, 0, dpr, 0, 0);
    g.clearRect(0, 0, size, size);
    const cx = size / 2, cy = size / 2, R = size / 2 - 4;
    const a0 = Math.PI * 0.75, a1 = Math.PI * 2.25;
    const f = Math.max(0, Math.min(1, toFrac(v)));
    const ang = a0 + (a1 - a0) * f;
    const cs = getComputedStyle(document.documentElement);
    const flat = ['live', 'lmx'].includes(document.documentElement.getAttribute('data-theme'));
    const disc = cs.getPropertyValue('--faint').trim() || '#5b606a';
    const ring = cs.getPropertyValue('--dim').trim() || '#8b909a';
    const accent = cs.getPropertyValue('--a2').trim() || '#4fc3f7';
    if (flat) {
      // Плоский диск как у панорамы.
      g.beginPath(); g.arc(cx, cy, R, 0, 7);
      g.fillStyle = disc; g.fill();
      g.strokeStyle = ring; g.lineWidth = 2.5; g.stroke();
      // Дуга значения — ОТ НАЧАЛА (a0) ДО ТЕКУЩЕГО (ang) по часовой.
      g.beginPath(); g.arc(cx, cy, R - 3, a0, ang);
      g.strokeStyle = accent; g.lineWidth = 3; g.lineCap = 'round'; g.stroke();
      // Насечка-указатель.
      g.beginPath();
      g.moveTo(cx + Math.cos(ang) * (R * 0.26), cy + Math.sin(ang) * (R * 0.26));
      g.lineTo(cx + Math.cos(ang) * (R * 0.78), cy + Math.sin(ang) * (R * 0.78));
      g.strokeStyle = ring; g.lineWidth = 2.5; g.lineCap = 'round'; g.stroke();
    } else {
      // Объёмный диск (стандарт).
      g.beginPath(); g.arc(cx, cy, R, 0, 7);
      const gr = g.createRadialGradient(cx - R * .3, cy - R * .35, 1, cx, cy, R);
      gr.addColorStop(0, '#9a9fa6'); gr.addColorStop(.55, '#6f757d'); gr.addColorStop(1, '#4a4f56');
      g.fillStyle = gr; g.fill();
      g.strokeStyle = 'rgba(0,0,0,.55)'; g.lineWidth = 1.5; g.stroke();
      // Дуга значения от начала до текущего.
      g.beginPath(); g.arc(cx, cy, R - 3, a0, ang);
      g.strokeStyle = accent; g.lineWidth = 3.5; g.lineCap = 'round'; g.stroke();
      g.beginPath();
      g.moveTo(cx + Math.cos(ang) * (R * 0.30), cy + Math.sin(ang) * (R * 0.30));
      g.lineTo(cx + Math.cos(ang) * (R * 0.82), cy + Math.sin(ang) * (R * 0.82));
      g.strokeStyle = '#afafaf'; g.lineWidth = 2.8; g.lineCap = 'round'; g.stroke();
    }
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

  // Подсказка-описание: наведение/перетаскивание сообщает текст через глобальное
  // событие 'mixg-hint' (слушает EDIT-экран и показывает плашку внизу справа).
  // pointerleave/up без drag — скрыть.
  let hintText = hint || '';
  const emitHint = (show) => {
    document.dispatchEvent(new CustomEvent('mixg-hint', { detail: { text: show ? hintText : '' } }));
  };
  cv.addEventListener('pointerenter', () => emitHint(true));
  cv.addEventListener('pointerleave', () => { if (!drag) emitHint(false); });
  cv.addEventListener('pointerdown', () => emitHint(true));
  window.addEventListener('pointerup', () => { if (hintText) emitHint(false); });
  root.setHint = (t) => { hintText = t || ''; };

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
  let alive = true, timer = null, wasConnected = false;
  const tick = async () => {
    if (!alive) return;
    if (host) {
      if (host.isConnected) wasConnected = true;
      else if (wasConnected) { alive = false; return; }
    }
    try {
      const r = await api.slotMeters(kind, ch, slot);
      if (alive && r?.meters) cb(r.meters);
    } catch { /* движок выключен — пропускаем кадр */ }
    if (alive) timer = setTimeout(tick, intervalMs);
  };
  timer = setTimeout(tick, 30);
  return () => { alive = false; clearTimeout(timer); };
}

/* ---------- Спектр (RTA) ----------
   Опрос /api/spectrum. scope='master' — мастер-выход; scope='eq' с
   kind/ch/slot — сигнал ПОСЛЕ этого слота (спектр эквалайзера).

   Возвращает функцию остановки. cb({db, low, high}). */
export function startSpectrum(host, cb, intervalMs = 66, target = null) {
  let alive = true, timer = null, wasConnected = false;
  // target: {kind, ch, slot} — тап после слота; null — мастер.

  // Предпочитаем SSE-push спектра (бинарный кадр, без round-trip — стабильно
  // на Wi-Fi). Поток ленивый: открыт только пока экран смотрит спектр.
  if (typeof EventSource !== 'undefined') {
    const qs = target
      ? `kind=${encodeURIComponent(target.kind)}&ch=${target.ch}&slot=${target.slot}`
      : `kind=master&ch=-1&slot=-1`;
    const stop = subscribeMeterFrames(
      `/api/spectrum/stream?${qs}&hz=${Math.max(10, Math.min(30, Math.round(1000 / Math.max(33, intervalMs))))}`,
      (f) => {
        if (host) {
          if (host.isConnected) wasConnected = true;
          else if (wasConnected) { alive = false; stop && stop(); return; }
        }
        if (f && f.spectrum && f.spectrum.length) {
          cb({ db: Array.from(f.spectrum), low: 20, high: 20000,
               scope: target ? 'eq' : 'master' });
        }
      });
    if (stop) return () => { alive = false; stop(); };
  }

  // Fallback: старый JSON-poll (если EventSource нет).
  const qs = target
    ? `scope=eq&kind=${encodeURIComponent(target.kind)}&ch=${target.ch}&slot=${target.slot}`
    : 'scope=master';
  const tick = async () => {
    if (!alive) return;
    if (host) {
      if (host.isConnected) wasConnected = true;
      else if (wasConnected) { alive = false; return; }
    }
    try {
      const r = await api.spectrumAt(qs);
      if (alive && r?.ok && Array.isArray(r.db)) {
        cb({ db: r.db, low: r.low_hz, high: r.high_hz, scope: r.scope });
      }
    } catch { /* анализатор не готов / движок выключен */ }
    if (alive) timer = setTimeout(tick, Math.max(66, intervalMs));
  };
  timer = setTimeout(tick, 30);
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
export const dbToFrac = (db) => ((Math.max(dB_MIN, Math.min(dB_MAX, db))) - dB_MIN) / (dB_MAX - dB_MIN);

// Единый размер всех кнобов во всех плагинах (для сенсорного экрана).
// Меняется в одном месте — все нативные панели становятся одинаковыми.
export const KNOB_SIZE = 60;

/* ---------- Кэш частоты дискретизации движка ---------- */
// Для отрисовки форм отдельных полос (RBJ/APO) нужен SR. Берём из
// /api/status один раз и кэшируем; при недоступности — 48000.
let _sr = 48000, _srFetched = false;
export function engineSampleRate() { return _sr; }
export async function primeSampleRate() {
  if (_srFetched) return _sr;
  _srFetched = true;
  try {
    const r = await fetch('/api/status');
    const j = await r.json();
    if (j && j.rate > 0) _sr = j.rate;
  } catch { /* оставляем дефолт */ }
  return _sr;
}
