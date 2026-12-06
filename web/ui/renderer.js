/* ==========================================================================
   MIX.G — рендерер раскладки.

   Берёт модель (layout-model.js) + данные сессии и рисует экран:
     • зоны размножают ТЕМПЛЕЙТ полосы по числу каналов/шин/AUX/FX;
     • блоки шаблона рисуются компонентами из референса;
     • привязка блока решает, к какому параметру он привязан.

   Рендерер НЕ содержит стилей компонентов — они берутся из reference.css,
   скопированного из approved-референса без изменений.
   ========================================================================== */

import {
  BLOCK_KINDS, ZONE_KINDS, blockStyle, gridX, gridY, resolveStrip
} from './layout-model.js';

/* ---------- Fader law (из Ardour: pbd/control_math.h) ------------------
   Линейная связка position↔dB «уводит в тишину срзу»: почти весь ход
   приходится на −60..−20 dB. Ardour использует IEC-подобную кривую:
     position_to_gain(pos) = exp(((pos^(1/8)*198)-192)/6 * ln2)  (gain 0..2)
   Больше хода в полезной зоне (−20..+6 dB), тишина — только у самого низа. */
const FADER_MAX_DB = 6;   // Ardour gain=2 → +6 dB
function faderPosToDb(pos) {
  pos = Math.max(0, Math.min(1, pos));
  if (pos === 0) return -Infinity;
  const gain = Math.exp(((Math.pow(pos, 1 / 8) * 198) - 192) / 6 * Math.LN2);
  return 20 * Math.log10(gain);
}
function faderDbToPos(db) {
  if (!isFinite(db)) return 0;
  const gain = Math.pow(10, db / 20);
  if (gain <= 0) return 0;
  return Math.min(1, Math.max(0, Math.pow((6 * Math.log2(gain) + 192) / 198, 8)));
}

/* ---------- Canvas-рисование кноба (1:1 из референса) ---------- */
export function drawKnob(cv, o) {
  const dpr = Math.max(1, devicePixelRatio || 1), size = o.size;
  if (cv.width !== size * dpr) {
    cv.width = size * dpr; cv.height = size * dpr;
    cv.style.width = size + 'px'; cv.style.height = size + 'px';
  }
  const g = cv.getContext('2d');
  g.setTransform(dpr, 0, 0, dpr, 0, 0);
  g.clearRect(0, 0, size, size);
  const cx = size / 2, cy = size / 2, R = size / 2 - 6;
  const a0 = Math.PI * 0.75, a1 = Math.PI * 2.25;
  const ang = a0 + (a1 - a0) * o.n;
  const arc = o.fromCenter === false ? ang : a0;

  // Плоский вид (тема LMX): сплошные цвета, без градиентов и свечения.
  if (document.documentElement.getAttribute('data-theme') === 'lmx') {
    const cs = getComputedStyle(document.documentElement);
    const panel2 = cs.getPropertyValue('--panel2').trim() || '#232a31';
    const edge   = cs.getPropertyValue('--edge').trim()   || '#2e3740';
    const edgeHi = cs.getPropertyValue('--edgeHi').trim() || '#3a4550';
    g.beginPath(); g.arc(cx, cy, R, 0, 7); g.fillStyle = panel2; g.fill();
    g.lineWidth = 1; g.strokeStyle = edge; g.stroke();
    g.beginPath(); g.arc(cx, cy, R - 2, a0, a1);
    g.strokeStyle = edge; g.lineWidth = 4; g.lineCap = 'round'; g.stroke();
    g.beginPath(); g.arc(cx, cy, R - 2, Math.min(arc, ang), Math.max(arc, ang));
    g.strokeStyle = o.color; g.lineWidth = 4; g.stroke();
    g.beginPath(); g.arc(cx, cy, R * .8, 0, 7); g.fillStyle = panel2; g.fill();
    g.strokeStyle = edgeHi; g.lineWidth = 1; g.stroke();
    g.beginPath(); g.moveTo(cx, cy);
    g.lineTo(cx + Math.cos(ang) * (R * .74), cy + Math.sin(ang) * (R * .74));
    g.strokeStyle = o.color; g.lineWidth = 3; g.lineCap = 'round'; g.stroke();
    return;
  }

  const outer = g.createLinearGradient(0, 0, 0, size);
  outer.addColorStop(0, '#454b57'); outer.addColorStop(.45, '#2a2e38'); outer.addColorStop(1, '#0e1014');
  g.beginPath(); g.arc(cx, cy, R, 0, 7); g.fillStyle = outer; g.fill();
  g.beginPath(); g.arc(cx, cy, R - 0.6, Math.PI * 1.05, Math.PI * 1.95);
  g.strokeStyle = 'rgba(255,255,255,.14)'; g.lineWidth = 1.2; g.stroke();
  g.beginPath(); g.arc(cx, cy, R - 2, a0, a1);
  g.strokeStyle = '#14161b'; g.lineWidth = 4.5; g.lineCap = 'round'; g.stroke();
  g.beginPath(); g.arc(cx, cy, R - 2, Math.min(arc, ang), Math.max(arc, ang));
  g.strokeStyle = o.color; g.lineWidth = 4.5;
  g.shadowColor = o.color; g.shadowBlur = 8; g.stroke(); g.shadowBlur = 0;

  const body = g.createRadialGradient(cx - R * .32, cy - R * .38, 2, cx, cy, R * .8);
  body.addColorStop(0, '#3c4250'); body.addColorStop(.5, '#242731'); body.addColorStop(1, '#13151a');
  g.beginPath(); g.arc(cx, cy, R * .8, 0, 7); g.fillStyle = body; g.fill();
  g.strokeStyle = 'rgba(0,0,0,.85)'; g.lineWidth = 1.6; g.stroke();
  g.beginPath(); g.moveTo(cx, cy);
  g.lineTo(cx + Math.cos(ang) * (R * .74), cy + Math.sin(ang) * (R * .74));
  g.strokeStyle = o.color; g.lineWidth = 3.2; g.lineCap = 'round';
  g.shadowColor = o.color; g.shadowBlur = 6; g.stroke(); g.shadowBlur = 0;
}

/* ---------- Вспомогательные ---------- */
const clamp = (v, a, b) => v < a ? a : v > b ? b : v;

function el(tag, cls, html) {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  if (html != null) e.innerHTML = html;
  return e;
}

/* ==========================================================================
   Блоки: каждый возвращает DOM-элемент, заполняющий свой прямоугольник.
   Все классы — из reference.css (референс).
   ========================================================================== */

function renderKnob(screen, b, value, onChange) {
  const cv = el('canvas', 'knob');
  const wrap = el('div', 'knob-fill');
  wrap.appendChild(cv);
  const min = b.props.min ?? 0, max = b.props.max ?? 1;
  let v = value ?? b.props.def ?? min;
  const norm = (v - min) / (max - min || 1);
  const color = `var(${b.color})`;
  const redraw = () => {
    const r = wrap.getBoundingClientRect();
    const size = Math.max(28, Math.min(r.width, r.height) - 4);
    drawKnob(cv, { size, n: clamp(norm, 0, 1), color, fromCenter: true });
  };
  queueMicrotask(redraw);
  window.addEventListener('resize', redraw);

  let drag = null;
  cv.style.cursor = 'ns-resize';
  const onMove = (e) => {
    if (!drag || (drag.id !== undefined && e.pointerId !== undefined && e.pointerId !== drag.id)) return;
    const n = clamp(drag.n + (drag.y - e.clientY) / 140, 0, 1);
    v = min + n * (max - min);
    redraw();
    if (onChange) onChange(v);
  };
  const onUp = () => {
    if (!drag) return;
    drag = null;
    window.removeEventListener('pointermove', onMove);
    window.removeEventListener('pointerup', onUp);
    window.removeEventListener('pointercancel', onUp);
  };
  cv.addEventListener('pointerdown', e => {
    if (e.button !== 0 && e.button !== undefined) return;
    e.preventDefault();
    drag = { y: e.clientY, n: clamp(norm, 0, 1), id: e.pointerId };
    window.addEventListener('pointermove', onMove);
    window.addEventListener('pointerup', onUp);
    window.addEventListener('pointercancel', onUp);
  });
  return wrap;
}

function renderFader(b, value, onChange) {
  const f = el('div', 'fader-fill-wrap');
  // Нейтральный фейдер: ручка/заливка — серые, не в цвет канала. Так метр
  // (цветной, слева) и фейдер (нейтральный, справа) визуально не путаются.
  const neutral = !!b.props?.neutral;
  const plate = !!b.props?.plate;   // широкая прямоугольная ручка (референс)
  const cap = el('div', 'fader-cap' + (neutral ? ' neutral' : '') + (plate ? ' plate' : ''));
  const track = el('div', 'fader-track');
  const fill = el('div', 'fader-fill' + (neutral ? ' neutral' : ''));
  const zero = el('div', 'fader-zero' + (neutral ? ' neutral' : ''));
  f.append(track, fill, zero, cap);
  f.style.setProperty('--fc', `var(${b.color})`);

  const min = b.props.min ?? -60, max = b.props.max ?? 10;
  let v = value ?? b.props.def ?? 0;

  const layout = () => {
    const H = f.clientHeight || 200, pad = 10;
    // Плашка (референс) — горизонтальный прямоугольник: высота ~1.8u,
    // ширина = ширина блока. Круглая ручка — квадрат со стороной ~2.2u.
    const capH = plate ? Math.min(48, H * 0.09) : Math.min(52, H * 0.2);
    const usable = H - 2 * pad;
    const pos = faderDbToPos(v);
    const frac = 1 - pos;           // 0 сверху (макс) … 1 снизу (тишина)
    const y = pad + frac * usable;
    if (plate) {
      cap.style.width = '100%';
      cap.style.height = capH + 'px';
      cap.style.marginLeft = '0';
    } else {
      cap.style.width = cap.style.height = capH + 'px';
      cap.style.marginLeft = (-capH / 2) + 'px';
    }
    cap.style.top = (y - capH / 2) + 'px';
    fill.style.top = (y + capH / 2 - 2) + 'px';
    fill.style.bottom = (pad - 2) + 'px';
    zero.style.top = (pad + (1 - faderDbToPos(0)) * usable - 1) + 'px';
  };
  queueMicrotask(layout);
  window.addEventListener('resize', layout);

  let drag = null;
  // Тяга через window-listeners, а не setPointerCapture на cap: каптив
  // терялся (элемент уходит из-под курсора / перерисовка) и движение
  // фейдера обрывалось после первого пикселя. На window — не теряется.
  const onMove = (e) => {
    if (!drag || (drag.id !== undefined && e.pointerId !== undefined && e.pointerId !== drag.id)) return;
    const H = f.clientHeight || 200, pad = 10, usable = H - 2 * pad;
    const r = f.getBoundingClientRect();
    const frac = clamp((e.clientY - r.top - pad) / usable, 0, 1);
    // Fader law: frac(0…1 сверху) → dB через кривую Ardour.
    v = faderPosToDb(1 - frac);
    if (!isFinite(v)) v = min;
    layout();
    if (onChange) onChange(v);
  };
  const onUp = (e) => {
    if (!drag) return;
    drag = null;
    window.removeEventListener('pointermove', onMove);
    window.removeEventListener('pointerup', onUp);
    window.removeEventListener('pointercancel', onUp);
  };
  cap.addEventListener('pointerdown', e => {
    if (e.button !== 0 && e.button !== undefined) return;
    e.preventDefault();
    drag = { id: e.pointerId };
    window.addEventListener('pointermove', onMove);
    window.addEventListener('pointerup', onUp);
    window.addEventListener('pointercancel', onUp);
  });
  return f;
}

// Уровень 0..1 (шкала −60…+10) → clip-path бара (оставлено для совместимости).
function meterClip(level01) {
  const hidden = 100 - clamp(level01, 0, 1) * 100;
  return `inset(${hidden}% 0 0 0)`;
}

/* ---------- Canvas-метр (DPR + ResizeObserver + градиент) ----------
   Чёткий на любой плотности (devicePixelRatio), сам подстраивается под
   размер контейнера, рисует бар зелёный→жёлтый→красный + голубой пик.
   Уровень (target) задаётся извне через setTarget(0..1); сглаживание —
   быстрая атака, медленный спад. Пик-холд — линия сверху. */
class MeterCanvas {
  constructor(wrap) {
    this.wrap = wrap;
    this.cv = document.createElement('canvas');
    this.cv.className = 'ch-meter-cv';
    wrap.appendChild(this.cv);
    this.g = this.cv.getContext('2d');
    this.dpr = 1;
    this.shown = 0;      // сглаженный уровень
    this.target = 0;     // целевой
    this.peak = 0;       // пик (линия)
    this.tp = null;      // true-peak db→доля (только мастер)
    this.ro = new ResizeObserver(() => this.resize());
    this.ro.observe(wrap);
    this.resize();
    this._raf = requestAnimationFrame(() => this.tick());
  }
  resize() {
    const r = this.wrap.getBoundingClientRect();
    this.dpr = Math.max(1, devicePixelRatio || 1);
    this.w = Math.max(1, r.width);
    this.h = Math.max(1, r.height);
    this.cv.width = Math.round(this.w * this.dpr);
    this.cv.height = Math.round(this.h * this.dpr);
    this.cv.style.width = this.w + 'px';
    this.cv.style.height = this.h + 'px';
    this.g.setTransform(this.dpr, 0, 0, this.dpr, 0, 0);
    this.draw();
  }
  setTarget(v) { this.target = clamp(v, 0, 1); }
  setTruePeak(frac) { this.tp = (frac == null || !isFinite(frac)) ? null : clamp(frac, 0, 1); }
  tick() {
    if (!this.wrap.isConnected) { cancelAnimationFrame(this._raf); this.ro.disconnect(); return; }
    // Атака быстро, спад медленно (в долях шкалы за кадр).
    if (this.target >= this.shown) this.shown += (this.target - this.shown) * 0.5;
    else this.shown += (this.target - this.shown) * 0.12;
    // Пик: держим максимум, потом медленно опускаем.
    if (this.shown > this.peak) this.peak = this.shown;
    else this.peak = Math.max(this.shown, this.peak - 0.004);
    this.draw();
    this._raf = requestAnimationFrame(() => this.tick());
  }
  draw() {
    const g = this.g, w = this.w, h = this.h, lv = this.shown;
    g.clearRect(0, 0, w, h);
    if (lv <= 0.002) { this._drawPeak(w, h); return; }
    const barH = h * lv, y = h - barH;
    const grad = g.createLinearGradient(0, h, 0, 0);
    grad.addColorStop(0, '#00ff00');
    grad.addColorStop(0.6, '#00ff00');
    grad.addColorStop(0.85, '#ffff00');
    grad.addColorStop(1, '#ff0000');
    g.fillStyle = grad;
    g.fillRect(0, y, w, barH);
    // Голубой отблеск на пике (как на фото).
    if (lv > 0.9) {
      g.fillStyle = '#00e5ff';
      g.fillRect(0, y, w, Math.min(barH, 8));
    }
    this._drawPeak(w, h);
  }
  _drawPeak(w, h) {
    if (this.peak > 0.002) {
      const py = h - h * this.peak;
      this.g.fillStyle = '#fff';
      this.g.fillRect(0, Math.max(0, py - 1), w, 1.5);
    }
    if (this.tp != null) {
      const ty = h - h * this.tp;
      this.g.fillStyle = '#ffb300';
      this.g.fillRect(0, Math.max(0, ty - 1), w, 2);
    }
  }
}

function renderMeter(level) {
  const m = el('div', 'ch-meter');
  m.style.height = '100%';
  m._meter = new MeterCanvas(m);

  // Если уровень передаётся функцией — тянем его в кадре (большой стрип в EDIT).
  // В MIX значения подаёт applyMeters через setTarget (общий балестик).
  if (typeof level === 'function') {
    const tick = () => {
      if (!m.isConnected) return;
      m._meter.setTarget(level());
      requestAnimationFrame(tick);
    };
    requestAnimationFrame(tick);
  }
  return m;
}

function renderScale() {
  const s = el('div', 'ch-scale');
  [[10,'+10'],[6,'+6'],[2,'+2'],[0,'0'],[-2,'−2'],[-6,'−6'],[-10,'−10'],
   [-20,'−20'],[-30,'−30'],[-40,'−40'],[-60,'−∞']].forEach(([db, lab]) => {
    const i = el('i');
    // Риски по той же fader-law, что и ручка (Ardour control_math),
    // иначе метки не совпадают с положением фейдера.
    i.style.top = ((1 - faderDbToPos(db)) * 100) + '%';
    if (db === 0 || db === 10 || db === -60) i.className = 'major';
    i.appendChild(el('span', null, lab));
    s.appendChild(i);
  });
  s.style.height = '100%';
  return s;
}

function renderButton(b, on, onToggle) {
  const btn = el('button', b.props.style === 'solo' ? 'solo-btn'
                     : b.props.style === 'mute' ? 'mute-btn' : 'btn');
  btn.textContent = b.props.text || '—';
  if (on) btn.classList.add('on');
  btn.addEventListener('click', () => {
    btn.classList.toggle('on');
    if (onToggle) onToggle(btn.classList.contains('on'));
  });
  return btn;
}

function renderToggle(b, on, onToggle) {
  const t = el('div', 'tgl' + (on ? ' on' : ''));
  t.style.setProperty('--fc', `var(${b.color})`);
  t.addEventListener('click', () => {
    t.classList.toggle('on');
    if (onToggle) onToggle(t.classList.contains('on'));
  });
  return t;
}

function renderSelect(b) {
  const s = el('select', 'sel');
  (b.props.options || []).forEach(o => {
    const op = el('option', null, o);
    s.appendChild(op);
  });
  return s;
}

function renderLed(ctx) {
  const box = el('div', 'clip-row');
  const led = el('div', 'clip-led');
  const val = el('span', 'clip-val', '');
  box.append(led, val);
  // Живое значение фейдера (дБ) рядом с клип-LED, как в референсе/UI.html.
  const fv = ctx?.value?.('faderDb');
  const fmt = (db) => (!isFinite(db) || db <= -60) ? '−∞'
    : (db > 0 ? '+' : '') + db.toFixed(1);
  if (typeof fv === 'function') {
    const tick = () => { if (!box.isConnected) return; val.textContent = fmt(fv()); requestAnimationFrame(tick); };
    requestAnimationFrame(tick);
  } else if (fv != null) {
    val.textContent = fmt(fv);
  }
  return box;
}

/* Панель — визуальный контейнер/фон (рамка, мягкая заливка). Не параметр. */
function renderPanel(b) {
  const p = el('div', 'ui-panel');
  const fill = b.props?.fill || 'soft';
  p.classList.add('fill-' + fill);
  if (b.props?.radius != null)
    p.style.borderRadius = (b.props.radius | 0) + 'px';
  if (b.props?.text) p.appendChild(el('div', 'ui-panel-title', b.props.text));
  return p;
}

/* Разделитель — линия (горизонтальная/вертикальная). */
function renderDivider(b) {
  const d = el('div', 'ui-divider ' + (b.props?.orient === 'v' ? 'v' : 'h'));
  return d;
}

function renderLabel(b) {
  const l = el('div', 'block-label', b.props.text || '');
  return l;
}

function renderSlider(b, onChange) {
  const s = el('div', 'sl');
  s.style.setProperty('--fc', `var(${b.color})`);
  s.append(el('div', 'sl-trk'), el('div', 'sl-fill'), el('div', 'sl-kn'));
  const fill = s.querySelector('.sl-fill'), kn = s.querySelector('.sl-kn');
  const min = b.props.min ?? -60, max = b.props.max ?? 6;
  let v = b.props.def ?? min;
  const layout = () => {
    const n = clamp((v - min) / (max - min), 0, 1);
    fill.style.width = (n * 100) + '%';
    kn.style.left = (n * 100) + '%';
  };
  queueMicrotask(layout);
  const fromX = cx => {
    const r = s.getBoundingClientRect();
    const n = clamp((cx - r.left) / r.width, 0, 1);
    return min + n * (max - min);
  };
  let drag = false;
  const onMove = (e) => { if (drag) { v = fromX(e.clientX); layout(); if (onChange) onChange(v); } };
  const onUp = () => {
    if (!drag) return; drag = false;
    window.removeEventListener('pointermove', onMove);
    window.removeEventListener('pointerup', onUp);
    window.removeEventListener('pointercancel', onUp);
  };
  s.addEventListener('pointerdown', e => {
    drag = true; v = fromX(e.clientX); layout(); if (onChange) onChange(v);
    window.addEventListener('pointermove', onMove);
    window.addEventListener('pointerup', onUp);
    window.addEventListener('pointercancel', onUp);
  });
  return s;
}

function renderPanner(b, value, onChange) {
  // Панорама-ЛИНИЯ: тонкий горизонтальный слайдер (0 в центре), без кноба.
  if (b.props?.line) return renderPanLine(b, value, onChange);
  const wrap = el('div', 'panner-fill');
  const cv = el('canvas', 'panner-knob');
  wrap.appendChild(cv);
  let pan = value ?? 0;
  const getComputedColor = (name) => getComputedStyle(document.documentElement)
    .getPropertyValue(name).trim() || '#888';
  const theme = () => document.documentElement.getAttribute('data-theme');
  const isFlat = () => theme() === 'lmx' || theme() === 'live';
  // Весь кноб рисуется на canvas: L [диск с насечкой] R и «C» сверху.
  // Размер берётся из контейнера (адаптив): при ресайзе окна/u — пересчёт.
  const draw = () => {
    const W = Math.max(40, wrap.clientWidth || 120);
    const H = Math.max(40, wrap.clientHeight || 100);
    const dpr = Math.max(1, devicePixelRatio || 1);
    cv.width = Math.round(W * dpr); cv.height = Math.round(H * dpr);
    cv.style.width = W + 'px'; cv.style.height = H + 'px';
    const g = cv.getContext('2d');
    g.setTransform(dpr, 0, 0, dpr, 0, 0);
    g.clearRect(0, 0, W, H);
    // Диск — % от меньшей стороны (есть место под C сверху и L/R по 45°).
    const R = Math.min(W * 0.27, H * 0.30);
    const cx = W / 2, cy = H / 2 - R * 0.14;
    const a0 = Math.PI * 0.75, a1 = Math.PI * 2.25;   // 135° / 405° (=45°)
    const ang = a0 + (a1 - a0) * ((pan + 1) / 2), mid = (a0 + a1) / 2;
    const accent = getComputedColor(b.color);

    // Подписи L / R / C — прямо на canvas, размер шрифта от R.
    g.font = `600 ${Math.max(9, R * 0.46)}px "Segoe UI",Roboto,sans-serif`;
    g.textAlign = 'center'; g.textBaseline = 'middle';
    const labelCol = isFlat() ? '#ffffff' : '#a4a4a4';
    g.fillStyle = labelCol;
    const rl = R + R * 0.46;
    g.fillText('L', cx + Math.cos(a0) * rl, cy + Math.sin(a0) * rl);
    g.fillText('R', cx + Math.cos(a1) * rl, cy + Math.sin(a1) * rl);
    g.fillText('C', cx, cy - R - R * 0.42);

    if (isFlat()) {
      const discCol = getComputedColor('--faint') || '#5b606a';
      const ringCol = getComputedColor('--dim') || '#8b909a';
      g.beginPath(); g.arc(cx, cy, R, 0, 7);
      g.fillStyle = discCol; g.fill();
      g.strokeStyle = ringCol; g.lineWidth = Math.max(2, R * 0.11); g.stroke();
      g.beginPath();
      g.moveTo(cx + Math.cos(ang) * (R * .28), cy + Math.sin(ang) * (R * .28));
      g.lineTo(cx + Math.cos(ang) * (R * .82), cy + Math.sin(ang) * (R * .82));
      g.strokeStyle = ringCol; g.lineWidth = Math.max(2, R * 0.11); g.lineCap = 'round'; g.stroke();
      return;
    }

    const body = g.createRadialGradient(cx - R * .3, cy - R * .35, 1, cx, cy, R);
    body.addColorStop(0, '#9a9fa6'); body.addColorStop(.55, '#6f757d'); body.addColorStop(1, '#4a4f56');
    g.beginPath(); g.arc(cx, cy, R, 0, 7); g.fillStyle = body; g.fill();
    g.strokeStyle = 'rgba(0,0,0,.55)'; g.lineWidth = 1.5; g.stroke();
    g.beginPath(); g.arc(cx, cy, R - 3, a0, a1);
    g.strokeStyle = 'rgba(0,0,0,.35)'; g.lineWidth = 3; g.lineCap = 'round'; g.stroke();
    g.beginPath(); g.arc(cx, cy, R - 3, Math.min(mid, ang), Math.max(mid, ang));
    g.strokeStyle = accent; g.lineWidth = 3; g.stroke();
    g.beginPath();
    g.moveTo(cx + Math.cos(ang) * (R * .32), cy + Math.sin(ang) * (R * .32));
    g.lineTo(cx + Math.cos(ang) * (R * .82), cy + Math.sin(ang) * (R * .82));
    g.strokeStyle = '#afafaf'; g.lineWidth = 3; g.lineCap = 'round'; g.stroke();
  };

  queueMicrotask(draw);
  // Адаптив: ResizeObserver по контейнеру (ресайз окна/u) + resize fallback.
  const ro = new ResizeObserver(() => { if (wrap.isConnected) draw(); else ro.disconnect(); });
  ro.observe(wrap);
  const onResize = () => { if (cv.isConnected) draw(); else window.removeEventListener('resize', onResize); };
  window.addEventListener('resize', onResize);

  let drag = null;
  const onMove = (e) => {
    if (!drag || (drag.id !== undefined && e.pointerId !== undefined && e.pointerId !== drag.id)) return;
    pan = clamp(drag.v + (drag.y - e.clientY) / 70, -1, 1);
    draw();
    if (onChange) onChange(pan);
  };
  const onUp = () => {
    if (!drag) return;
    drag = null;
    window.removeEventListener('pointermove', onMove);
    window.removeEventListener('pointerup', onUp);
    window.removeEventListener('pointercancel', onUp);
  };
  cv.addEventListener('pointerdown', e => {
    if (e.button !== 0 && e.button !== undefined) return;
    e.preventDefault();
    drag = { y: e.clientY, v: pan, id: e.pointerId };
    window.addEventListener('pointermove', onMove);
    window.addEventListener('pointerup', onUp);
    window.addEventListener('pointercancel', onUp);
  });
  // Двойной клик — центр. Значение ОБЯЗАТЕЛЬНО уходит в движок, иначе
  // кнопка сбрасывалась только на экране, а в сессии оставался старый pan.
  cv.addEventListener('dblclick', () => {
    pan = 0;
    draw();
    if (onChange) onChange(0);
  });
  return wrap;
}

function renderPanLine(b, value, onChange) {
  const w = el('div', 'pan-line');
  const trk = el('div', 'pan-line-trk');
  const fill = el('div', 'pan-line-fill');
  const kn  = el('div', 'pan-line-kn');
  w.append(trk, fill, kn);
  w.style.setProperty('--fc', `var(${b.color})`);
  let pan = clamp(value ?? 0, -1, 1);
  const layout = () => {
    const n = (pan + 1) / 2;                 // 0..1, 0.5 = центр
    kn.style.left = (n * 100) + '%';
    const c = 50;                            // заливка от центра к ручке
    fill.style.left = Math.min(c, n * 100) + '%';
    fill.style.width = Math.abs(n * 100 - c) + '%';
  };
  queueMicrotask(layout);
  const fromX = cx => {
    const r = w.getBoundingClientRect();
    return clamp((cx - r.left) / r.width * 2 - 1, -1, 1);
  };
  let drag = null;
  const onMove = (e) => {
    if (!drag || (drag.id !== undefined && e.pointerId !== undefined && e.pointerId !== drag.id)) return;
    pan = fromX(e.clientX); layout(); if (onChange) onChange(pan);
  };
  const onUp = () => {
    if (!drag) return; drag = null;
    window.removeEventListener('pointermove', onMove);
    window.removeEventListener('pointerup', onUp);
    window.removeEventListener('pointercancel', onUp);
  };
  w.addEventListener('pointerdown', e => {
    if (e.button !== 0 && e.button !== undefined) return;
    e.preventDefault();
    drag = { id: e.pointerId };
    pan = fromX(e.clientX); layout(); if (onChange) onChange(pan);
    window.addEventListener('pointermove', onMove);
    window.addEventListener('pointerup', onUp);
    window.addEventListener('pointercancel', onUp);
  });
  w.addEventListener('dblclick', () => { pan = 0; layout(); if (onChange) onChange(0); });
  return w;
}

function renderName(b, text, color) {
  const n = el('div', 'ch-name');
  n.textContent = text || 'CH';
  n.style.color = `var(${color})`;
  return n;
}

/* ==========================================================================
   Отрисовка одного блока внутри полосы
   ========================================================================== */

export function renderBlock(screen, b, ctx) {
  const box = el('div', 'block');
  Object.assign(box.style, blockStyle(screen, b));
  box.style.setProperty('--fc', `var(${b.color})`);
  box.dataset.blockId = b.id;
  box.dataset.scope = ctx.scope || 'template';
  if (ctx.zone) box.dataset.zone = ctx.zone;

  const bind = b.bind || {};
  const p = bind.param;

  let inner;
  switch (b.kind) {
    case 'knob':    inner = renderKnob(screen, b, ctx.value?.(p), v => ctx.set?.(p, v)); break;
    case 'fader':   inner = renderFader(b, ctx.value?.(p), v => ctx.set?.(p, v)); break;
    case 'meter':
      // Передаём саму функцию: renderMeter сам тянет значение в кадре.
      // Блок с props.chan='L'|'R' — канал стерео-метра (шины/мастер всегда
      // стерео) — берёт свой уровень и маркируется data-chan.
      {
        const ch = b.props?.chan;
        const src = ch === 'L' ? (ctx.levelL || ctx.level)
                  : ch === 'R' ? (ctx.levelR || ctx.level)
                  : (ctx.level || 0);
        const meter = renderMeter(src || 0);
        if (ch) meter.dataset.chan = ch;
        // props.fill: метр заполняет ширину блока (а не 26% от него).
        if (b.props?.fill) meter.classList.add('fill');
        inner = meter;
      }
      break;
    case 'scale':   inner = renderScale(); break;
    case 'button':  inner = renderButton(b, ctx.state?.(p), on => ctx.toggle?.(p, on)); break;
    case 'toggle':  inner = renderToggle(b, ctx.state?.(p), on => ctx.toggle?.(p, on)); break;
    case 'select':  inner = renderSelect(b); break;
    case 'led':     inner = renderLed(ctx); break;
    case 'label':   inner = renderLabel(b); break;
    case 'slider':  inner = renderSlider(b, v => ctx.set?.(p, v)); break;
    case 'panner':  inner = renderPanner(b, ctx.value?.(p), v => ctx.set?.(p, v)); break;
    case 'name':    inner = renderName(b, ctx.title?.(), ctx.titleColor?.() || b.color); break;
    case 'tabs':    inner = el('div', 'tabs-inline'); break;
    case 'panel':   inner = renderPanel(b); break;
    case 'divider': inner = renderDivider(b); break;
    default:        inner = el('div', null, b.kind);
  }
  box.appendChild(inner);

  // Уголок ресайза (виден только в режиме редактирования и у выделенного блока).
  const handle = el('div', 'resize-handle');
  box.appendChild(handle);

  return box;
}

/* ==========================================================================
   Отрисовка полосы (шаблон, размноженный на объект)
   ========================================================================== */

export function renderStrip(screen, template, ctx) {
  const strip = el('div', 'strip grid-strip');
  strip.style.position = 'relative';
  strip.style.width = (template.w * gridX(screen)) + 'px';
  strip.style.height = (template.h * gridY(screen)) + 'px';
  strip.style.padding = '0';
  strip.style.setProperty('--fc', `var(${ctx.color || '--a1'})`);

  const gX = gridX(screen), gY = gridY(screen);
  const resolved = resolveStrip(template);

  // Блоки с props.body (метр/шкала/фейдер) оборачиваем в ОДИН контейнер
  // с отступом (margin) от краёв — они визуально одна группа.
  const MARGIN = 0.18;  // в единицах u
  const bodyItems = resolved.filter(({ b }) => b.props && b.props.body);
  const rest      = resolved.filter(({ b }) => !(b.props && b.props.body));

  if (bodyItems.length) {
    let minX = Infinity, minY = Infinity, maxX = -Infinity, maxY = -Infinity;
    for (const { b, y, h } of bodyItems) {
      minX = Math.min(minX, b.x); maxX = Math.max(maxX, b.x + b.w);
      minY = Math.min(minY, y);   maxY = Math.max(maxY, y + h);
    }
    const m = MARGIN * gX;
    const grpW = (maxX - minX) * gX - 2 * m;
    const grpH = (maxY - minY) * gY - 2 * m;
    const grp = el('div', 'strip-group');
    grp.style.cssText = `position:absolute;left:${minX*gX + m}px;top:${minY*gY + m}px;`
      + `width:${grpW}px;height:${grpH}px;overflow:hidden;`;
    for (const { b, y, h } of bodyItems) {
      const node = renderBlock(screen, b, ctx);
      // Все тело-блоки делят один вертикальный диапазон → умещаются в группу:
      // top=0, высота = высоте группы (с учётом margin). Ширина — своя,
      // прижат к 0 правым к сжатию.
      let left = b.x*gX - (minX*gX + m);
      let width = b.w*gX;
      if (left + width > grpW) width = Math.max(1, grpW - left);
      node.style.left = left + 'px';
      node.style.width = width + 'px';
      node.style.top = '0px';
      node.style.height = grpH + 'px';
      grp.appendChild(node);
    }
    strip.appendChild(grp);
  }

  // Остальные блоки — прямо в strip (абсолют).
  for (const { b, y, h } of rest) {
    const node = renderBlock(screen, b, ctx);
    node.style.top = (y * gY) + 'px';
    node.style.height = (h * gY) + 'px';
    strip.appendChild(node);
  }
  return strip;
}

/* ==========================================================================
   Отрисовка зоны: полосы подряд
   ========================================================================== */

export function renderZone(screen, zone, items, template, makeCtx, opts = {}) {
  const z = el('div', 'zone');
  z.dataset.kind = zone.kind;
  z.style.display = 'flex';
  z.style.alignItems = 'flex-start';
  z.style.gap = '0';

  items.forEach((item, i) => {
    const ctx = makeCtx(item);
    ctx.zone = zone.kind;             // шаблон ищется по зоне
    const s = renderStrip(screen, template, ctx);
    s.dataset.localIndex = i;
    const ref = `${zone.kind}:${item.id ?? i}`;
    s.dataset.ref = ref;
    // Выделение активной сущности: клик выбирает, EDIT работает с ней.
    if (opts.selectedRef === ref) s.classList.add('selected');
    if (opts.onSelect) {
      s.addEventListener('pointerdown', e => {
        // Не мешаем тянуть фейдер/крутить ручки внутри полосы.
        if (e.target.closest('.resize-handle, input, canvas')) return;
        opts.onSelect(ref, item, zone.kind);
      });
    }
    if (opts.onOpen) {
      s.addEventListener('dblclick', e => {
        // Паннер сам обрабатывает dblclick (сброс в центр) — не мешаем.
        // Прочие canvas (кнобы) и остальное — открывают EDIT.
        if (e.target.closest('.resize-handle, input, .panner-knob')) return;
        opts.onOpen(ref, item, zone.kind);
      });
    }
    z.appendChild(s);
  });

  // Добавление сущности — узкая вертикальная кнопка в конце зоны.
  // Мастер — единственный в своём роде, у него ничего не добавляется.
  if (opts.onAdd && zone.kind !== 'master') {
    const add = el('button', 'zone-add', '+');
    add.title = opts.addTitle || 'Добавить';
    add.addEventListener('click', opts.onAdd);
    z.appendChild(add);
  }
  return z;
}

export { ZONE_KINDS, BLOCK_KINDS, meterClip };
