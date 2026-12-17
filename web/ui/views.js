/* ==========================================================================
   MIX.G — Views: слой ВИЗУАЛИЗАЦИИ (представление) отдельно от КОМПОНЕНТОВ.

   Контракт (скелет ≠ вид):
     КОМПОНЕНТ (renderer.js / native-controls.js) знает ПОВЕДЕНИЕ:
       • диапазон (min/max/log/step), направление (3/4 оборота | многовитковый |
         от середины | от края), зону захвата (pointer), emit onChange(value);
       • считает ГЕОМЕТРИЮ/СОСТОЯНИЕ и передаёт её сюда как `st`.
     VIEW (этот файл) знает только, КАК РИСОВАТЬ:
       • берёт палитру из tokens темы (theme.js) и состояние `st`;
       • НЕ хранит значений и НЕ обрабатывает ввод.

   Все draw-функции получают 2D-контекст `g` уже с DPR-трансформом
   (координаты в CSS-пикселях) и объект `st`:
     Knob:   { size, frac, fromCenter, accent, value, tokens }
     Meter:  { w, h, level, peak, tp, tokens }       (level/peak/tp — 0..1)
     Panner: { w, h, pan(-1..1), accent, tokens }
     Fader:  { w, h, pos(0..1), neutral, plate, tokens }  (обычно CSS — не здесь)

   Тема может подменить любой View: theme.views = { Knob, Meter, Panner, ... }.
   По умолчанию используется DEFAULT_VIEWS — рисует по токенам (solid/flat).
   ========================================================================== */

/* ---- утилиты ---- */
function col(tokens, cssVar, fallback) {
  // cssVar вида '--a2' → текущее значение из getComputedStyle (учитывает тему).
  if (!cssVar) return fallback;
  if (cssVar.startsWith('var(')) {
    const name = cssVar.slice(4, -1).trim();
    const v = getComputedStyle(document.documentElement).getPropertyValue(name).trim();
    return v || fallback;
  }
  return cssVar;
}
function edgeLo(tokens) {
  return getComputedStyle(document.documentElement).getPropertyValue('--edgeLo').trim()
      || (tokens && tokens.edgeLo) || '#14161b';
}

/* ============================ KNOB ============================ */
/* ЭТАЛОН: 1:1 approved-референс (объёмный) и flat-вид темы (knobStyle). */
function drawKnob(g, st) {
  const size = st.size;
  const cx = size / 2, cy = size / 2, R = size / 2 - 6;
  const a0 = Math.PI * 0.75, a1 = Math.PI * 2.25;
  const ang = a0 + (a1 - a0) * st.frac;
  // Обычные кнопы — дуга ОТ КРАЯ (a0…ang); fromCenter:true — от середины.
  const arc = st.fromCenter === true ? (a0 + a1) / 2 : a0;
  const t = st.tokens;
  const accent = col(t, st.accent, t.a2);
  const panel2 = getComputedStyle(document.documentElement).getPropertyValue('--panel2').trim() || t.panel2;
  const edge   = getComputedStyle(document.documentElement).getPropertyValue('--edge').trim()   || t.edge;
  const edgeHi = getComputedStyle(document.documentElement).getPropertyValue('--edgeHi').trim() || t.edgeHi;

  // Плоский вид: сплошные цвета, без градиентов и свечения.
  if (t.knobStyle === 'flat') {
    g.beginPath(); g.arc(cx, cy, R, 0, 7); g.fillStyle = panel2; g.fill();
    g.lineWidth = 1; g.strokeStyle = edge; g.stroke();
    g.beginPath(); g.arc(cx, cy, R - 2, a0, a1);
    g.strokeStyle = edge; g.lineWidth = 4; g.lineCap = 'round'; g.stroke();
    g.beginPath(); g.arc(cx, cy, R - 2, Math.min(arc, ang), Math.max(arc, ang));
    g.strokeStyle = accent; g.lineWidth = 4; g.stroke();
    g.beginPath(); g.arc(cx, cy, R * .8, 0, 7); g.fillStyle = panel2; g.fill();
    g.strokeStyle = edgeHi; g.lineWidth = 1; g.stroke();
    g.beginPath(); g.moveTo(cx, cy);
    g.lineTo(cx + Math.cos(ang) * (R * .74), cy + Math.sin(ang) * (R * .74));
    g.strokeStyle = accent; g.lineWidth = 3; g.lineCap = 'round'; g.stroke();
    return;
  }

  // Объёмный вид (solid): градиентный диск + свечение дуги/указателя.
  const kb = t.knobBody || ['#3c4250', '#242731', '#13151a'];
  const outer = g.createLinearGradient(0, 0, 0, size);
  outer.addColorStop(0, kb[0]); outer.addColorStop(.45, kb[1]); outer.addColorStop(1, kb[2]);
  g.beginPath(); g.arc(cx, cy, R, 0, 7); g.fillStyle = outer; g.fill();
  g.beginPath(); g.arc(cx, cy, R - 0.6, Math.PI * 1.05, Math.PI * 1.95);
  g.strokeStyle = 'rgba(255,255,255,.14)'; g.lineWidth = 1.2; g.stroke();
  g.beginPath(); g.arc(cx, cy, R - 2, a0, a1);
  g.strokeStyle = edgeLo(t); g.lineWidth = 4.5; g.lineCap = 'round'; g.stroke();
  g.beginPath(); g.arc(cx, cy, R - 2, Math.min(arc, ang), Math.max(arc, ang));
  g.strokeStyle = accent; g.lineWidth = 4.5;
  g.shadowColor = accent; g.shadowBlur = 8; g.stroke(); g.shadowBlur = 0;

  const body = g.createRadialGradient(cx - R * .32, cy - R * .38, 2, cx, cy, R * .8);
  body.addColorStop(0, kb[0]); body.addColorStop(.5, kb[1]); body.addColorStop(1, kb[2]);
  g.beginPath(); g.arc(cx, cy, R * .8, 0, 7); g.fillStyle = body; g.fill();
  g.strokeStyle = 'rgba(0,0,0,.85)'; g.lineWidth = 1.6; g.stroke();
  g.beginPath(); g.moveTo(cx, cy);
  g.lineTo(cx + Math.cos(ang) * (R * .74), cy + Math.sin(ang) * (R * .74));
  g.strokeStyle = t.knobIndicator || accent; g.lineWidth = 3.2; g.lineCap = 'round';
  g.shadowColor = accent; g.shadowBlur = 6; g.stroke(); g.shadowBlur = 0;
}

/* ============================ METER ============================ */
function drawMeter(g, st) {
  const { w, h, level, peak, tp, tokens } = st;
  g.clearRect(0, 0, w, h);
  if (level > 0.002) {
    const barH = h * level, y = h - barH;
    const grad = g.createLinearGradient(0, h, 0, 0);
    const stops = [0, 0.6, 0.85, 1];
    const cols = tokens.meterGrad || ['#00ff00', '#00ff00', '#ffff00', '#ff0000'];
    for (let i = 0; i < 4; ++i) grad.addColorStop(stops[i], cols[i]);
    g.fillStyle = grad;
    g.fillRect(0, y, w, barH);
    if (level > 0.9) { g.fillStyle = tokens.meterPeak || '#00e5ff'; g.fillRect(0, y, w, Math.min(barH, 8)); }
  }
  if (peak > 0.002) {
    const py = h - h * peak;
    g.fillStyle = '#fff'; g.fillRect(0, Math.max(0, py - 1), w, 1.5);
  }
  if (tp != null) {
    const ty = h - h * tp;
    g.fillStyle = '#ffb300'; g.fillRect(0, Math.max(0, ty - 1), w, 2);
  }
}

/* ============================ PANNER ============================ */
/* 1:1 по эталону layout-a-reference (.pan-knob 72px):
   - диск — квадрат по МЕНЬШЕЙ стороне контейнера, R = side/2 - 5;
   - центрирован; дуга 135°..405°, active от середины до угла, со свечением;
   - НИКАКИХ L/R/C на canvas (в эталоне шкала — отдельный .pan-scale). */
function drawPanner(g, st) {
  const { w: W, h: H, pan, tokens } = st;
  g.clearRect(0, 0, W, H);
  const side = Math.min(W, H);                 // квадрат — всегда круглый диск
  const R = side / 2 - 5;
  const cx = W / 2, cy = H / 2;
  const a0 = Math.PI * 0.75, a1 = Math.PI * 2.25;
  const ang = a0 + (a1 - a0) * ((pan + 1) / 2), mid = (a0 + a1) / 2;
  const t = tokens;
  const accent = col(t, st.accent, t.a2);
  const flat = t.knobStyle === 'flat';

  if (flat) {
    const discCol = t.faint || '#5b606a', ringCol = t.dim || '#8b909a';
    g.beginPath(); g.arc(cx, cy, R, 0, 7); g.fillStyle = discCol; g.fill();
    g.strokeStyle = ringCol; g.lineWidth = Math.max(2, R * 0.11); g.stroke();
    g.beginPath(); g.arc(cx, cy, R - 2, a0, a1);
    g.strokeStyle = ringCol; g.lineWidth = 3; g.lineCap = 'round'; g.stroke();
    g.beginPath(); g.arc(cx, cy, R - 2, Math.min(mid, ang), Math.max(mid, ang));
    g.strokeStyle = accent; g.lineWidth = 3; g.stroke();
    g.beginPath();
    g.moveTo(cx + Math.cos(ang) * (R * .28), cy + Math.sin(ang) * (R * .28));
    g.lineTo(cx + Math.cos(ang) * (R * .82), cy + Math.sin(ang) * (R * .82));
    g.strokeStyle = ringCol; g.lineWidth = Math.max(2, R * 0.11); g.lineCap = 'round'; g.stroke();
    return;
  }

  // Объёмный диск (эталон): внешнее кольцо-градиент, тёмная дорожка дуги,
  // active-дуга со свечением, тело диска, указатель.
  const kb = t.knobBody || ['#454b57', '#2a2e38', '#0e1014'];
  const outer = g.createLinearGradient(0, 0, 0, side);
  outer.addColorStop(0, kb[0]); outer.addColorStop(.45, kb[1]); outer.addColorStop(1, kb[2]);
  g.beginPath(); g.arc(cx, cy, R, 0, 7); g.fillStyle = outer; g.fill();
  g.beginPath(); g.arc(cx, cy, R - 2, a0, a1);
  g.strokeStyle = edgeLo(t); g.lineWidth = 3.5; g.lineCap = 'round'; g.stroke();
  g.beginPath(); g.arc(cx, cy, R - 2, Math.min(mid, ang), Math.max(mid, ang));
  g.strokeStyle = accent; g.lineWidth = 3.5;
  g.shadowColor = accent; g.shadowBlur = 6; g.stroke(); g.shadowBlur = 0;

  const body = g.createRadialGradient(cx - R * .32, cy - R * .38, 1, cx, cy, R * .78);
  body.addColorStop(0, kb[0]); body.addColorStop(.5, kb[1]); body.addColorStop(1, kb[2]);
  g.beginPath(); g.arc(cx, cy, R * .78, 0, 7); g.fillStyle = body; g.fill();
  g.strokeStyle = 'rgba(0,0,0,.85)'; g.lineWidth = 1.3; g.stroke();
  g.beginPath(); g.moveTo(cx, cy);
  g.lineTo(cx + Math.cos(ang) * (R * .72), cy + Math.sin(ang) * (R * .72));
  g.strokeStyle = t.knobIndicator || accent; g.lineWidth = 2.6; g.lineCap = 'round'; g.stroke();
}

/* ============================ DEFAULT VIEWS ============================ */
export const DefaultKnobView   = { draw: drawKnob };
export const DefaultMeterView  = { draw: drawMeter };
export const DefaultPannerView = { draw: drawPanner };

/* ============================ GLASS VIEW (Aurora) ============================
   Стеклянный объёмный кноб: тёмное тело с бликом сверху, светящаяся дуга и
   "стеклянное" кольцо. Подменяется темой через theme.views.Knob. */
function drawKnobGlass(g, st) {
  const size = st.size;
  const cx = size / 2, cy = size / 2, R = size / 2 - 5;
  const a0 = Math.PI * 0.75, a1 = Math.PI * 2.25;
  const ang = a0 + (a1 - a0) * st.frac;
  const arc = st.fromCenter === true ? (a0 + a1) / 2 : a0;
  const t = st.tokens;
  const accent = col(t, st.accent, t.a2 || '#38bdf8');

  // Внешний "стеклянный" корпус.
  const shell = g.createLinearGradient(0, 0, 0, size);
  shell.addColorStop(0, 'rgba(120,150,190,.35)');
  shell.addColorStop(.5, 'rgba(30,40,55,.9)');
  shell.addColorStop(1, 'rgba(8,12,18,1)');
  g.beginPath(); g.arc(cx, cy, R, 0, 7); g.fillStyle = shell; g.fill();
  g.strokeStyle = 'rgba(140,180,220,.22)'; g.lineWidth = 1; g.stroke();

  // Дорожка дуги + активная дуга со свечением.
  g.beginPath(); g.arc(cx, cy, R - 2, a0, a1);
  g.strokeStyle = 'rgba(0,0,0,.5)'; g.lineWidth = 5; g.lineCap = 'round'; g.stroke();
  g.beginPath(); g.arc(cx, cy, R - 2, Math.min(arc, ang), Math.max(arc, ang));
  g.strokeStyle = accent; g.lineWidth = 5;
  g.shadowColor = accent; g.shadowBlur = 12; g.stroke(); g.shadowBlur = 0;

  // Внутренний диск.
  const body = g.createRadialGradient(cx - R * .3, cy - R * .45, 2, cx, cy, R * .8);
  body.addColorStop(0, 'rgba(70,86,110,1)');
  body.addColorStop(.6, 'rgba(28,35,48,1)');
  body.addColorStop(1, 'rgba(12,16,24,1)');
  g.beginPath(); g.arc(cx, cy, R * .78, 0, 7); g.fillStyle = body; g.fill();
  g.strokeStyle = 'rgba(0,0,0,.6)'; g.lineWidth = 1.5; g.stroke();

  // Стеклянный блик сверху-слева.
  g.beginPath();
  g.ellipse(cx - R * .18, cy - R * .34, R * .42, R * .22, -0.5, 0, Math.PI * 2);
  const gl = g.createLinearGradient(cx, cy - R * .6, cx, cy);
  gl.addColorStop(0, 'rgba(255,255,255,.35)'); gl.addColorStop(1, 'rgba(255,255,255,0)');
  g.fillStyle = gl; g.fill();

  // Указатель.
  g.beginPath(); g.moveTo(cx, cy);
  g.lineTo(cx + Math.cos(ang) * (R * .72), cy + Math.sin(ang) * (R * .72));
  g.strokeStyle = '#eaf4ff'; g.lineWidth = 2.6; g.lineCap = 'round';
  g.shadowColor = accent; g.shadowBlur = 8; g.stroke(); g.shadowBlur = 0;
}

export const GlassKnobView = { draw: drawKnobGlass };

/* ============================ ARC INDICATOR (canvas поверх SVG-корпуса) ===
   Рисует ТОЛЬКО поверх корпуса: тёмную дорожку дуги, coloured дугу значения
   со слегка светящимся краем, и указатель. Корпус — SVG (knobBodySvg).
   st: { size, frac, fromCenter, accent, tokens } */
function drawArcIndicator(g, st) {
  const size = st.size;
  const cx = size / 2, cy = size / 2, R = size / 2 - 6;
  const a0 = Math.PI * 0.75, a1 = Math.PI * 2.25;
  const ang = a0 + (a1 - a0) * st.frac;
  const arc = st.fromCenter === true ? (a0 + a1) / 2 : a0;
  const t = st.tokens;
  const accent = col(t, st.accent, t.a2);
  g.clearRect(0, 0, size, size);

  // тёмная дорожка дуги.
  g.beginPath(); g.arc(cx, cy, R - 2, a0, a1);
  g.strokeStyle = 'rgba(0,0,0,.55)'; g.lineWidth = 4.5; g.lineCap = 'round'; g.stroke();

  // дуга значения + лёгкое свечение (без shadowBlur — два прохода).
  if (Math.abs(ang - arc) > 0.001) {
    const drawArc = (lw, alpha) => {
      g.beginPath();
      g.arc(cx, cy, R - 2, Math.min(arc, ang), Math.max(arc, ang));
      g.strokeStyle = alpha < 1 ? hexA(accent, alpha) : accent;
      g.lineWidth = lw; g.lineCap = 'round'; g.stroke();
    };
    drawArc(9, 0.18);     // мягкия ореол дуги
    drawArc(4.5, 1);      // сама дуга
  }

  // указатель.
  g.beginPath(); g.moveTo(cx, cy);
  g.lineTo(cx + Math.cos(ang) * (R * 0.74), cy + Math.sin(ang) * (R * 0.74));
  g.strokeStyle = t.knobIndicator || accent; g.lineWidth = 3; g.lineCap = 'round';
  g.stroke();
}

export const ArcIndicatorView = { draw: drawArcIndicator };

/* #rrggbb + alpha → rgba(). Если не hex — вернуть как есть (лучше, чем ломать). */
function hexA(hex, a) {
  const m = /^#?([0-9a-f]{6})$/i.exec((hex || '').trim());
  if (!m) return hex;
  const n = parseInt(m[1], 16);
  return `rgba(${(n >> 16) & 255},${(n >> 8) & 255},${n & 255},${a})`;
}

/* ==========================================================================
   SVG-СКЕЛЕТ: статичная «красота» (чёткий вектор на любой DPR).
   Возвращает готовый <svg> DOM-элемент. Динамику (уровень/RTA/свечение при
   drag) держим на canvas — SVG только рисует корпус. Тема меняет вид через
   tokens (цвета корпуса/линзы).
   ========================================================================== */
const SVGNS = 'http://www.w3.org/2000/svg';
function svgEl(name, attrs) {
  const e = document.createElementNS(SVGNS, name);
  if (attrs) for (const [k, v] of Object.entries(attrs)) e.setAttribute(k, v);
  return e;
}

/* Круглый cap фейдера: градиентный корпус + цветная линза-шар. 1:1 эталон.
   flat-тема (knobStyle:flat) — плоский корпус (панель + тонкая обводка)
   и плоская цветная метка-индикатор, без бликов и глянца. */
export function faderCapSvg({ size = 40, color = null, neutral = false, tokens } = {}) {
  const t = tokens || {};
  const s = Math.max(8, size);
  const r = s / 2;
  const flat = t.knobStyle === 'flat';
  const svg = svgEl('svg', {
    viewBox: `0 0 ${s} ${s}`,
    class: 'fader-cap-svg__inner', 'aria-hidden': 'true',
    preserveAspectRatio: 'xMidYMid meet',
  });
  const uid = 'cap' + Math.random().toString(36).slice(2, 8);
  if (flat) {
    // Плоский корпус: светлее панели, тонкая обводка; внутри — плоская
    // метка цвета полосы (как ручка в плоских темах).
    const fill = neutral ? 'var(--panel2)' : 'var(--raised)';
    svg.append(svgEl('circle', {
      cx: r, cy: r, r: r - 1, fill,
      stroke: 'var(--edgeHi)', 'stroke-width': 1.5,
    }));
    const lr = r * 0.40;
    svg.append(svgEl('circle', {
      cx: r, cy: r, r: lr,
      fill: color || 'var(--fc)',
      stroke: 'var(--edge)', 'stroke-width': 1,
    }));
    return svg;
  }
  const defs = svgEl('defs');
  // Корпус: объемный радиальный градиент.
  const body = svgEl('radialGradient', { id: uid + 'b', cx: '34%', cy: '28%', r: '75%' });
  const nb = neutral
    ? ['#5a616b', '#3a4049', '#171a1f']
    : (t.knobBody || ['#3c4250', '#2b2f3a', '#13151a']);
  body.append(svgEl('stop', { offset: '0%', 'stop-color': nb[0] }));
  body.append(svgEl('stop', { offset: '45%', 'stop-color': nb[1] }));
  body.append(svgEl('stop', { offset: '100%', 'stop-color': nb[2] }));
  defs.append(body);
  svg.append(defs);
  // Корпус.
  svg.append(svgEl('circle', { cx: r, cy: r, r: r - 1, fill: `url(#${uid}b)`,
    stroke: 'rgba(0,0,0,.7)', 'stroke-width': 1 }));
  // Блик сверху.
  svg.append(svgEl('ellipse', { cx: r * 0.72, cy: r * 0.5, rx: r * 0.5, ry: r * 0.3,
    fill: 'rgba(255,255,255,.16)' }));
  // Линза-шар: базовый цвет — линза (тема/CSS), блик — белый полупрозразный.
  const lr = r * 0.46;
  svg.append(svgEl('circle', { cx: r, cy: r, r: lr,
    fill: color || 'var(--fc)', stroke: 'rgba(0,0,0,.5)', 'stroke-width': 1.5 }));
  svg.append(svgEl('ellipse', { cx: r * 0.82, cy: r * 0.7, rx: lr * 0.6, ry: lr * 0.42,
    fill: 'rgba(255,255,255,.38)' }));
  return svg;
}

/* Статичный скелет фейдера: жёлоб-трек + засечка нуля. Вертикальные линии
   рисуются через preserveAspectRatio="none" (линии не искажаются). */
export function faderTrackSvg({ width = 18, height = 200, tokens } = {}) {
  const t = tokens || {};
  const w = Math.max(4, width), h = Math.max(20, height);
  const svg = svgEl('svg', {
    viewBox: `0 0 ${w} ${h}`,
    preserveAspectRatio: 'none', class: 'fader-track-svg__inner', 'aria-hidden': 'true',
  });
  const uid = 'trk' + Math.random().toString(36).slice(2, 8);
  const defs = svgEl('defs');
  const g = svgEl('linearGradient', { id: uid + 'g', x1: '0', y1: '0', x2: '1', y2: '0' });
  g.append(svgEl('stop', { offset: '0%', 'stop-color': '#050608' }));
  g.append(svgEl('stop', { offset: '45%', 'stop-color': '#101319' }));
  g.append(svgEl('stop', { offset: '55%', 'stop-color': '#0b0d11' }));
  g.append(svgEl('stop', { offset: '100%', 'stop-color': '#050608' }));
  defs.append(g); svg.append(defs);
  svg.append(svgEl('rect', { x: '0', y: '0', width: w, height: h, rx: w / 2,
    fill: `url(#${uid}g)`, stroke: '#000', 'stroke-width': 1 }));
  return svg;
}

/* Корпус кноба (SVG, статика): внешний диск + тёмная дорожка дуги + тело.
   ДУГА значения, УКАЗАТЕЛЬ и свечение — на canvas-слое поверх (view=draw).
   flat-тема (knobStyle:flat) — плоский вид без градиентов/бликов. */
export function knobBodySvg({ size = 40, tokens } = {}) {
  const t = tokens || {};
  const s = Math.max(8, size);
  const r = s / 2;
  const flat = t.knobStyle === 'flat';
  const svg = svgEl('svg', {
    viewBox: `0 0 ${s} ${s}`, class: 'knob-svg__inner',
    'aria-hidden': 'true', preserveAspectRatio: 'xMidYMid meet',
  });
  const uid = 'kn' + Math.random().toString(36).slice(2, 8);
  const defs = svgEl('defs');
  const kb = t.knobBody || ['#454b57', '#2a2e38', '#0e1014'];
  const bg = svgEl('linearGradient', { id: uid + 'g', x1: '0', y1: '0', x2: '0', y2: '1' });
  bg.append(svgEl('stop', { offset: '0%', 'stop-color': kb[0] }));
  bg.append(svgEl('stop', { offset: '45%', 'stop-color': kb[1] }));
  bg.append(svgEl('stop', { offset: '100%', 'stop-color': kb[2] }));
  const body = svgEl('radialGradient', { id: uid + 'b', cx: '32%', cy: '30%', r: '80%' });
  body.append(svgEl('stop', { offset: '0%', 'stop-color': kb[0] }));
  body.append(svgEl('stop', { offset: '55%', 'stop-color': kb[1] }));
  body.append(svgEl('stop', { offset: '100%', 'stop-color': kb[2] }));
  defs.append(bg, body);
  svg.append(defs);
  const R = r - 1;
  if (flat) {
    svg.append(svgEl('circle', { cx: r, cy: r, r: R, fill: 'var(--panel2)',
      stroke: 'var(--edge)', 'stroke-width': 1 }));
    svg.append(svgEl('circle', { cx: r, cy: r, r: R * 0.8, fill: 'var(--panel2)',
      stroke: 'var(--edgeHi)', 'stroke-width': 1 }));
    return svg;
  }
  // объёмный: внешний диск с градиентом и бликом сверху.
  svg.append(svgEl('circle', { cx: r, cy: r, r: R, fill: `url(#${uid}g)` }));
  svg.append(svgEl('path', {
    d: describeArc(r, r, R - 0.8, Math.PI * 1.05, Math.PI * 1.95),
    fill: 'none', stroke: 'rgba(255,255,255,.14)', 'stroke-width': 1.2 }));
  // внутреннее тело диска.
  svg.append(svgEl('circle', { cx: r, cy: r, r: R * 0.8, fill: `url(#${uid}b)`,
    stroke: 'rgba(0,0,0,.85)', 'stroke-width': 1.6 }));
  return svg;
}

/* Дуга окружности (для SVG path). */
function describeArc(cx, cy, rad, a0, a1) {
  const x0 = cx + Math.cos(a0) * rad, y0 = cy + Math.sin(a0) * rad;
  const x1 = cx + Math.cos(a1) * rad, y1 = cy + Math.sin(a1) * rad;
  const large = (a1 - a0) > Math.PI ? 1 : 0;
  return `M ${x0} ${y0} A ${rad} ${rad} 0 ${large} 1 ${x1} ${y1}`;
}

/* ==========================================================================
   DOM-элементы (fader-cap, led, button, toggle, slider, select).

   Это НЕ canvas — их вид задаётся CSS. Контракт View для них:
     vars(tokens) → объект CSS-переменных `--view-<elem>-<prop>`, которые
     навешиваются на :root (applyViewVars) и используются базовым CSS.
   Так тема меняет внешний вид тремя путями:
     1) токены (цвета/edge/raised — уже есть);
     2) свои значения vars в theme.views.<Elem>.vars (мелкая настройка);
     3) полностью свой CSS под html[data-theme] (полная пересборка).
   Компоненты (renderer.js) только строят DOM с классами и кладут --fc;
   поведение (drag/click/emit) — в них же.
   ========================================================================== */

function mix(a, b, p) {
  // Простое смешивание двух #hex — без зависимостей, для вычисленых vars.
  const pa = a.match(/\w\w/g).map(h => parseInt(h, 16));
  const pb = b.match(/\w\w/g).map(h => parseInt(h, 16));
  return '#' + pa.map((v, i) => Math.round(v + (pb[i] - v) * p).toString(16).padStart(2, '0')).join('');
}

const DefaultFaderView = {
  vars(t) {
    const neutral = '#aeb6c0';
    return {
      '--view-fader-cap-bg': `radial-gradient(circle at 34% 28%, ${mix('#ffffff', t.panel2, .10)} 0%, ${mix('#ffffff', t.panel2, .78)} 40%, ${t.edgeLo} 100%)`,
      '--view-fader-cap-dot': `var(--fc)`,
      '--view-fader-cap-neutral-bg': `radial-gradient(circle at 34% 28%, ${mix('#ffffff', t.edge, .05)} 0%, ${t.faint} 45%, ${t.edgeLo} 100%)`,
      '--view-fader-cap-plate-bg': `linear-gradient(180deg, ${t.dim} 0%, ${mix(t.dim, '#000000', .35)} 45%, ${t.edge} 100%)`,
      '--view-fader-track-bg': `linear-gradient(180deg, ${t.edgeLo}, ${t.raised})`,
      '--view-fader-fill-bg': `linear-gradient(180deg, ${mix('#ffffff', t.a2, .22)}, ${t.a2})`,
      '--view-fader-zero': neutral,
    };
  },
};

const DefaultLedView = {
  vars(t) {
    return {
      '--view-led-off-bg': `radial-gradient(circle at 35% 30%, ${mix('#ffffff', t.edgeLo, .18)}, ${t.edgeLo})`,
      '--view-led-on-bg': `radial-gradient(circle at 35% 30%, ${mix('#ffffff', t.danger, .3)}, ${t.danger})`,
      '--view-led-on-glow': t.danger,
    };
  },
};

const DefaultButtonView = {
  vars(t) {
    return {
      '--view-btn-bg': `linear-gradient(180deg, ${t.raised} 0%, ${t.panel2} 45%, ${t.edgeLo} 100%)`,
      '--view-btn-solo-bg': `linear-gradient(180deg, ${mix('#000000', t.a7, .60)}, ${mix('#000000', t.a7, .42)})`,
      '--view-btn-solo-on-bg': `linear-gradient(180deg, ${mix('#ffffff', t.a7, .35)}, ${t.a7})`,
      '--view-btn-mute-bg': `linear-gradient(180deg, ${mix('#000000', t.danger, .60)}, ${mix('#000000', t.danger, .42)})`,
      '--view-btn-mute-on-bg': `linear-gradient(180deg, ${mix('#ffffff', t.danger, .30)}, ${t.danger})`,
    };
  },
};

const DefaultToggleView = {
  vars(t) {
    return {
      '--view-toggle-track': `linear-gradient(180deg, ${t.edgeLo}, ${t.panel2})`,
      '--view-toggle-knob': `linear-gradient(180deg, ${mix('#ffffff', t.txt, .25)}, ${t.dim})`,
      '--view-toggle-on': `var(--fc)`,
    };
  },
};

const DefaultSliderView = {
  vars(t) {
    return {
      '--view-slider-trk': `linear-gradient(180deg, ${t.edgeLo}, ${t.raised})`,
      '--view-slider-fill': `linear-gradient(180deg, ${mix('#ffffff', t.a2, .22)}, ${t.a2})`,
      '--view-slider-knob': `radial-gradient(circle at 34% 28%, ${mix('#ffffff', t.panel2, .10)}, ${t.panel2} 45%, ${t.edgeLo})`,
      '--view-slider-dot': `var(--fc)`,
    };
  },
};

const DefaultSelectView = {
  vars(t) {
    return {
      '--view-select-bg': `linear-gradient(180deg, ${t.raised}, ${t.edgeLo})`,
      '--view-select-arrow': t.dim,
      '--view-select-label': t.txt,
    };
  },
};

export const DEFAULT_VIEWS = {
  Knob:   DefaultKnobView,
  Meter:  DefaultMeterView,
  Panner: DefaultPannerView,
  Arc:    ArcIndicatorView,
  Fader:  DefaultFaderView,
  Led:    DefaultLedView,
  Button: DefaultButtonView,
  Toggle: DefaultToggleView,
  Slider: DefaultSliderView,
  Select: DefaultSelectView,
};

/* Навесить vars всех (или указанного) DOM-View на :root.
   Вызывается из applyTheme(); тема может подменить views[X] — тогда её vars. */
export function applyViewVars(getView, tokens, names) {
  const root = document.documentElement;
  const list = names || ['Fader', 'Led', 'Button', 'Toggle', 'Slider', 'Select'];
  for (const name of list) {
    const v = getView(name);
    if (!v || typeof v.vars !== 'function') continue;
    const vars = v.vars(tokens) || {};
    for (const [k, val] of Object.entries(vars)) {
      if (typeof val === 'string') root.style.setProperty(k, val);
    }
  }
}
