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
import { getTheme, getTokens, knobView, arcView, onThemeChange } from './theme.js';
import { knobBodySvg } from './views.js';

/* Резолв CSS-цвета с элемента (учитывает var-цепочки) для canvas. */
function resolveFc(el) {
  let v = getComputedStyle(el).getPropertyValue('--fc').trim();
  let guard = 0;
  while (v.startsWith('var(') && guard++ < 8) {
    const name = v.slice(4, -1).trim();
    v = getComputedStyle(document.documentElement).getPropertyValue(name).trim() || v;
  }
  return v || '';
}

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
                           size = KNOB_SIZE, onChange, hint = '', format = null,
                           step: initStep = 0, pixelsForFull = 160, curve = 1 } = {}) {
  let v = Number.isFinite(value) ? value : min;
  let step = initStep || 0;
  // curve — нелинейность (pow): curve>1 — мелкий шаг у НИЗА (первые единицы
  // на большем ходе), крупнее к верху. curve=1 — линейно. log — собственный лог.
  const toFrac = (x) => {
    if (log) return Math.log(Math.max(1e-6, x) / min) / Math.log(max / min);
    const t = Math.max(0, Math.min(1, (x - min) / (max - min)));
    return curve === 1 ? t : Math.pow(t, 1 / curve);
  };
  const fromFrac = (f) => {
    if (log) return min * Math.pow(max / min, f);
    const t = curve === 1 ? f : Math.pow(f, curve);
    return min + t * (max - min);
  };

  const root = el('div', 'nk');
  root.style.width = size + 'px';
  // Гибрид: SVG-корпус (снизу) + canvas (сверху, дуга/указатель/свечение).
  const kb = el('div', 'kb-hybrid');
  kb.style.width = size + 'px'; kb.style.height = size + 'px';
  const bodySvg = knobBodySvg({ size, tokens: getTokens() });
  const cv = el('canvas', 'knob-arc');
  kb.append(bodySvg, cv);
  const dpr = Math.max(1, window.devicePixelRatio || 1);
  cv.width = size * dpr; cv.height = size * dpr;
  cv.style.width = size + 'px'; cv.style.height = size + 'px';
  const lbl = el('div', 'nk-lbl', label);
  const valEl = el('div', 'nk-val');
  root.append(kb, lbl, valEl);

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
  // setValue — программная установка значения (с перерисовкой дуги и подписи).
  const setV = (x) => { v = x; draw(); };

  const draw = () => {
    g.setTransform(dpr, 0, 0, dpr, 0, 0);
    g.clearRect(0, 0, size, size);
    const f = Math.max(0, Math.min(1, toFrac(v)));
    const t = getTokens();
    // Дуга/указатель (корпус — в SVG). 3/4 оборота от края, акцент темы.
    arcView().draw(g, {
      size, frac: f, fromCenter: false, accent: resolveFc(kb) || null, value: v, tokens: t,
    });
    valEl.textContent = fmt(v);
  };
  // Перерисовка при смене темы.
  const onTheme = () => {
    if (!kb.isConnected) return;
    const old = kb.querySelector('svg');
    const svg = knobBodySvg({ size, tokens: getTokens() });
    if (old) kb.replaceChild(svg, old); else kb.prepend(svg);
    draw();
  };
  onTheme.__dead = () => !kb.isConnected;
  onThemeChange(onTheme);

  let drag = null;
  const onMove = (e) => {
    if (!drag || (drag.id !== undefined && e.pointerId !== undefined && e.pointerId !== drag.id)) return;
    const f = Math.max(0, Math.min(1, drag.f + (drag.y - e.clientY) / pixelsForFull));
    v = q(fromFrac(f)); draw(); onChange?.(v);
  };
  const onUp = () => {
    if (!drag) return; drag = null;
    window.removeEventListener('pointermove', onMove);
    window.removeEventListener('pointerup', onUp);
    window.removeEventListener('pointercancel', onUp);
  };
  kb.addEventListener('pointerdown', e => {
    if (e.button !== 0 && e.button !== undefined) return;
    e.preventDefault();
    drag = { y: e.clientY, f: toFrac(v), id: e.pointerId };
    window.addEventListener('pointermove', onMove);
    window.addEventListener('pointerup', onUp);
    window.addEventListener('pointercancel', onUp);
  });
  kb.addEventListener('dblclick', () => { v = q(fromFrac(0.5)); draw(); onChange?.(v); });

  // Подсказка-описание: наведение/перетаскивание сообщает текст через глобальное
  // событие 'mixg-hint' (слушает EDIT-экран и показывает плашку внизу справа).
  // pointerleave/up без drag — скрыть.
  let hintText = hint || '';
  const emitHint = (show) => {
    document.dispatchEvent(new CustomEvent('mixg-hint', { detail: { text: show ? hintText : '' } }));
  };
  kb.addEventListener('pointerenter', () => emitHint(true));
  kb.addEventListener('pointerleave', () => { if (!drag) emitHint(false); });
  kb.addEventListener('pointerdown', () => emitHint(true));
  window.addEventListener('pointerup', () => { if (hintText) emitHint(false); });
  root.setHint = (t) => { hintText = t || ''; };

  draw();
  root.getValue = () => v;
  root.setValue = setV;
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

/* ---------- RTA: относительная шкала — та же, что у кривой АЧХ ----------
   Спектр (/api/spectrum) приходит в АБСОЛЮТНЫХ дБFS (обычно −40…−90). Раньше
   RTA рисовался на своей шкале (−120…+6 дБ на всю высоту графика), а кривая
   АЧХ — на сетке ±24/±30 дБ: спад АЧХ на 24 дБ на RTA выглядел как ~8 дБ по
   сетке («просело до −12, но не до −30»). Теперь опорный уровень (пик
   спектра с плавным отпусканием) ставится на +top дБ сетки, и RTA рисуется в
   тех же дБ: спад на N дБ = N дБ по сетке (совпадает с кривой фильтра).
   Возвращает { ref, map(rawDb) -> дБ на сетке графика }. */
export function rtaScale(prev, db, { top = 12, releaseDbPerSec = 6, dt = 0.066 } = {}) {
  let peak = -180;
  if (db) for (let i = 0; i < db.length; ++i) if (db[i] > peak) peak = db[i];
  let peakShown = peak;
  if (prev && Number.isFinite(prev.peakShown)) {
    // Атака мгновенная, отпускание плавное — кривая не дрожит по вертикали.
    peakShown = peak >= prev.peakShown ? peak
               : Math.max(peak, prev.peakShown - releaseDbPerSec * dt);
  }
  const ref = peakShown - top;       // пик окажется на +top дБ сетки
  return { peakShown, ref, map: (v) => v - ref };
}

// Единый размер всех кнобов во всех плагинах (для сенсорного экрана).
// Единый КРУПНЫЙ размер кнобов во всех плагинах = размеру кноба панорамы (72).
// Меняется в одном месте — все нативные панели становятся одинаковыми.
export const KNOB_SIZE = 72;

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
