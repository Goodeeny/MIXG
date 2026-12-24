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
import { getTokens, meterView, knobView, arcView, onThemeChange } from './theme.js';
import { faderCapSvg, knobBodySvg } from './views.js';

/* Резолв CSS-цвета с элемента в копнкретный hex/rgb (учитывает var).
   Нужен для canvas (canvas не понимает var(--fc)). */
function resolveCssColor(el, prop = '--fc') {
  const base = el || document.documentElement;
  let v = getComputedStyle(base).getPropertyValue(prop).trim();
  let guard = 0;
  while (v.startsWith('var(') && guard++ < 8) {
    const name = v.slice(4, -1).trim();
    v = getComputedStyle(document.documentElement).getPropertyValue(name).trim() || v;
  }
  return v || getComputedStyle(document.documentElement).getPropertyValue('--a1').trim() || '#3ddc84';
}

/* ---------- Синхронизация одинаковых контролов одного параметра ----------
   Один объект (напр. мастер) может быть нарисован ДВУМЯ полосами
   (левая в EDIT и правая master-рейл). Правка фейдера/панорамы в одной
   должна сразу отражаться в другой. Реестр живёт НА ОБЪЕКТЕ (item), т.к.
   обе полосы ссылаются на один и тот же session.master.
   setter(v) — только обновляет ВИД (без onChange), чтобы не было рекурсии. */
function ctrlReg(item, param, setter) {
  if (!item) return () => {};
  let m = item.__ctrl;
  if (!m) { m = Object.create(null); try { Object.defineProperty(item, '__ctrl', { value: m, enumerable: false }); } catch { item.__ctrl = m; } }
  let set = m[param];
  if (!set) { set = new Set(); m[param] = set; }
  set.add(setter);
  return () => { set.delete(setter); };
}
function ctrlBroadcast(item, param, value, except) {
  const m = item && item.__ctrl;
  const set = m && m[param];
  if (!set) return;
  for (const fn of [...set]) {
    if (fn === except) continue;
    // Мёртвые замыкания (DOM удалён при перерисовке) — вычищаем.
    if (fn.__dead && fn.__dead()) { set.delete(fn); continue; }
    try { fn(value); } catch { set.delete(fn); }
  }
}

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

/* ---------- Canvas-рисование кноба — через View (views.js) ---------- */
export function drawKnob(cv, o) {
  const dpr = Math.max(1, devicePixelRatio || 1), size = o.size;
  if (cv.width !== size * dpr) {
    cv.width = size * dpr; cv.height = size * dpr;
    cv.style.width = size + 'px'; cv.style.height = size + 'px';
  }
  const g = cv.getContext('2d');
  g.setTransform(dpr, 0, 0, dpr, 0, 0);
  g.clearRect(0, 0, size, size);
  knobView().draw(g, {
    size, frac: o.n, fromCenter: o.fromCenter === true, accent: o.color,
    value: o.value, tokens: getTokens(),
  });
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
  const wrap = el('div', 'knob-fill');
  const cv = el('div', 'kb-hybrid');
  const canvas = el('canvas', 'knob-arc');
  const bodySvg = knobBodySvg({ size: 40, tokens: getTokens() });
  cv.append(bodySvg, canvas);
  wrap.appendChild(cv);
  const min = b.props.min ?? 0, max = b.props.max ?? 1;
  let v = value ?? b.props.def ?? min;
  const norm = (v - min) / (max - min || 1);
  const color = `var(${b.color})`;
  const draw = () => {
    const r = wrap.getBoundingClientRect();
    const size = Math.max(28, Math.min(r.width, r.height) - 4);
    bodySvg.style.width = size + 'px'; bodySvg.style.height = size + 'px';
    const dpr = Math.max(1, devicePixelRatio || 1);
    canvas.width = Math.round(size * dpr); canvas.height = Math.round(size * dpr);
    canvas.style.width = size + 'px'; canvas.style.height = size + 'px';
    const g = canvas.getContext('2d');
    g.setTransform(dpr, 0, 0, dpr, 0, 0);
    arcView().draw(g, { size, frac: clamp(norm, 0, 1), fromCenter: false,
                        accent: resolveCssColor(cv), tokens: getTokens() });
  };
  queueMicrotask(draw);
  window.addEventListener('resize', draw);
  window.addEventListener('mixg-relayout', draw);
  const roK = new ResizeObserver(() => { if (wrap.isConnected) draw(); else roK.disconnect(); });
  try { roK.observe(wrap); } catch (e) { /* ignore */ }
  const onTheme = () => {
    if (!canvas.isConnected) { return; }
    const old = cv.querySelector('svg');
    const svg = knobBodySvg({ size: 40, tokens: getTokens() });
    if (old) cv.replaceChild(svg, old); else cv.prepend(svg);
    draw();
  };
  onTheme.__dead = () => !canvas.isConnected;
  onThemeChange(onTheme);

  let drag = null;
  cv.style.cursor = 'ns-resize';
  const onMove = (e) => {
    if (!drag || (drag.id !== undefined && e.pointerId !== undefined && e.pointerId !== drag.id)) return;
    const n = clamp(drag.n + (drag.y - e.clientY) / 140, 0, 1);
    v = min + n * (max - min);
    draw();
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

/* ---- Свечение выделения ручки фейдера на canvas-слое (гибрид SVG+canvas) ----
   SVG — статичный корпус; canvas — только пульсирующий ореол (дешёвый
   радиальный градиент, БЕЗ shadowBlur). Анимируется только при .selected. */
function attachCapGlow(cap, cv) {
  let raf = 0, t0 = 0, active = false;
  const SCALE = 2.2;   // canvas больше ручки, чтобы ореол не обрезался
  const resize = () => {
    const r = cap.getBoundingClientRect();
    const dpr = Math.max(1, devicePixelRatio || 1);
    const capSize = Math.max(8, Math.round(Math.min(r.width, r.height)));
    const s = Math.round(capSize * SCALE);
    if (cv.width !== Math.round(s * dpr) || cv.height !== Math.round(s * dpr)) {
      cv.width = Math.round(s * dpr); cv.height = Math.round(s * dpr);
      cv.style.width = s + 'px'; cv.style.height = s + 'px';
    }
    return { s, dpr, capSize };
  };
  const accent = () => {
    const cs = getComputedStyle(cap);
    let v = cs.getPropertyValue('--fc').trim();
    if (v.startsWith('var(')) {
      const name = v.slice(4, -1).trim();
      v = getComputedStyle(document.documentElement).getPropertyValue(name).trim() || v;
    }
    if (!v || v.startsWith('var(')) {
      v = getComputedStyle(document.documentElement).getPropertyValue('--a1').trim() || '#3ddc84';
    }
    return v;
  };
  const draw = (pulse) => {
    const { s, dpr, capSize } = resize();
    const g = cv.getContext('2d');
    g.setTransform(dpr, 0, 0, dpr, 0, 0);
    g.clearRect(0, 0, s, s);
    if (!active) return;
    const cx = s / 2, cy = s / 2;
    // Радиус ручки в пикселях canvas (корпус закрывает всё внутри).
    const capR = capSize / 2;
    // Ореол ПОД корпусом: от края ручки наружу → прозрачный край.
    const inR = capR * 0.95;                      // чуть под корпусом
    const outR = capR * (1.45 + 0.25 * pulse);    // затухание за краем
    const gr = g.createRadialGradient(cx, cy, inR, cx, cy, outR);
    const col = accent();
    const a = Math.round((0.55 + 0.40 * pulse) * 100);
    gr.addColorStop(0, `color-mix(in srgb, ${col} ${a}%, transparent)`);
    gr.addColorStop(0.45, `color-mix(in srgb, ${col} ${Math.round(a*0.55)}%, transparent)`);
    gr.addColorStop(1, `color-mix(in srgb, ${col} 0%, transparent)`);
    g.beginPath(); g.arc(cx, cy, outR, 0, 7); g.fillStyle = gr; g.fill();
  };
  const tick = (ts) => {
    if (!active) return;
    if (!t0) t0 = ts;
    const pulse = 0.5 - 0.5 * Math.cos((ts - t0) / 620 * Math.PI);
    draw(pulse);
    raf = requestAnimationFrame(tick);
  };
  const start = () => {
    if (active) return;
    active = true; t0 = 0; draw(0);
    raf = requestAnimationFrame(tick);
  };
  const stop = () => {
    active = false;
    if (raf) cancelAnimationFrame(raf); raf = 0;
    const g = cv.getContext('2d');
    g.setTransform(1, 0, 0, 1, 0, 0); g.clearRect(0, 0, cv.width, cv.height);
  };
  const stripOf = () => cap.closest('.strip') || cap.parentElement?.closest('.strip') || null;
  let mo = null;
  const bindStrip = () => {
    const strip = stripOf();
    if (!strip || mo) return strip;
    mo = new MutationObserver(() => sync());
    mo.observe(strip, { attributes: true, attributeFilter: ['class'] });
    return strip;
  };
  const sync = () => {
    const strip = bindStrip();
    (strip && strip.classList.contains('selected')) ? start() : stop();
  };
  // Cap вставляется в DOM ПОЗЖЕ (renderFader возвращает обёртку) — поэтому
  // ждём следующий кадр, когда .strip уже есть в документе.
  requestAnimationFrame(() => {
    sync();
    // После первого появления размера — перерисовать текущее состояние.
    if (active) draw(0.5);
  });
  const ro = new ResizeObserver(() => { sync(); if (active) draw(0.5); });
  try { ro.observe(cap); } catch (e) { /* ignore */ }
}

function renderFader(b, value, onChange, ctx, param) {
  const f = el('div', 'fader-fill-wrap');
  const neutral = !!b.props?.neutral;
  // Широкая прямоугольная ручка: явно в блоке или тема рисует plate
  // (Default — плоская пластина как в скелете/Zed).
  const plate = !!b.props?.plate || getTokens().capStyle === 'plate';
  const track = el('div', 'fader-track');
  const fill = el('div', 'fader-fill' + (neutral ? ' neutral' : ''));
  const zero = el('div', 'fader-zero' + (neutral ? ' neutral' : ''));
  const val = el('div', 'fader-val');   // значение dB над ручкой (как в эталоне)
  // Ручка: круглая -> SVG-скелет (чёткий вектор), plate -> DOM (прямоугольник).
  let cap;
  if (plate) {
    cap = el('div', 'fader-cap plate' + (neutral ? ' neutral' : ''));
  } else {
    cap = el('div', 'fader-cap-svg' + (neutral ? ' neutral' : ''));
    // Гибрид: свечение выделения — canvas-слой ПОД SVG-корпусом (ореол из-за края).
    // В flat-темах (knobStyle:flat — Zed/Live/LMX) ореол не нужен: canvas не создаём.
    if (getTokens().knobStyle !== 'flat') {
      const glowCv = el('canvas', 'fader-cap-glow');
      cap.appendChild(glowCv);
      attachCapGlow(cap, glowCv);
    }
    cap.appendChild(faderCapSvg({
      size: 40, color: null, neutral, tokens: getTokens(),
    }));
  }
  f.append(track, fill, zero, cap, val);
  // Обновление SVG-cap при смене темы (пересобрать с новыми токенами).
  const onTheme = () => {
    if (!plate && cap.isConnected) {
      const old = cap.querySelector('.fader-cap-svg__inner');
      const svg = faderCapSvg({ size: 40, color: null, neutral, tokens: getTokens() });
      svg.classList.add('fader-cap-svg__inner');
      if (old) cap.replaceChild(svg, old); else cap.prepend(svg);
    }
  };
  onTheme.__dead = () => !cap.isConnected;
  onThemeChange(onTheme);
  // Цвет полосы наследуется (--fc от .strip) — не перебиваем его b.color.

  const min = b.props.min ?? -60, max = b.props.max ?? 10;
  let v = value ?? b.props.def ?? 0;
  const fmtDb = (db) => (!isFinite(db) || db <= -60) ? '−∞' : (db > 0 ? '+' : '') + db.toFixed(1) + ' dB';

  const layout = () => {
    const H = f.clientHeight || 200, W = f.clientWidth || 100, pad = 10;
    // Круглая ручка: размер по ВЫСОТЕ блока (одинаков у каналов/шин/мастера),
    // без привязки к ширине колонки фейдера — иначе у мастера (узкая колонка)
    // кап меньше, чем у каналов.
    // Пластина (plate): высота ~1.1u (как в скелете/Zed) — масштабируется
    // вместе с u, а не с высотой трека (иначе на длинном фейдере огромная).
    const uPx = parseFloat(getComputedStyle(document.documentElement).getPropertyValue('--u')) || 16;
    const capH = plate
      ? Math.max(16, Math.min(28, uPx * 1.1))
      : Math.max(22, Math.min(64, H * 0.22));
    const usable = H - 2 * pad;
    const pos = faderDbToPos(v);
    const frac = 1 - pos;           // 0 сверху (макс) … 1 снизу (тишина)
    const y = pad + frac * usable;
    if (plate) {
      cap.style.width = '100%';
      cap.style.height = capH + 'px';
      cap.style.marginLeft = '0';
    } else {
      // SVG-cap центрируется CSS-трансформом (translateX(-50%)) — margin не нужен.
      cap.style.width = capH + 'px';
      cap.style.height = capH + 'px';
    }
    cap.style.top = (y - capH / 2) + 'px';
    fill.style.top = (y + capH / 2 - 2) + 'px';
    fill.style.bottom = (pad - 2) + 'px';
    zero.style.top = (pad + (1 - faderDbToPos(0)) * usable - 1) + 'px';
    // Значение — над ручкой (как в эталоне), не выше верха блока.
    val.textContent = fmtDb(v);
    const vh = val.offsetHeight || 14;
    val.style.top = Math.max(0, y - capH / 2 - vh - 2) + 'px';
  };
  queueMicrotask(layout);
  window.addEventListener('resize', layout);
  window.addEventListener('mixg-relayout', layout);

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
    // Синхронно двигаем такой же фейдер того же параметра (напр. правый
    // мастер-рейл, когда правим левый в EDIT) — без onChange у соседа.
    ctrlBroadcast(ctx && ctx.item, param, v, applyExternal);
    if (onChange) onChange(v);
  };
  // Внешнее обновление (правит СОСЕДНИЙ фейдер того же параметра):
  // только перерисовать вид, без onChange (иначе рекурсия).
  const applyExternal = (nv) => {
    if (nv === undefined || nv === null || !isFinite(nv)) return;
    v = nv; layout();
  };
  applyExternal.__dead = () => !f.isConnected;
  ctrlReg(ctx && ctx.item, param, applyExternal);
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
    this.shown = 0;      // сглаженный уровень (постфейдер)
    this.target = 0;     // целевой
    this.peak = 0;       // пик (линия)
    this.preShown = 0;   // сглаженный PRE-fader уровень (вход)
    this.preTarget = 0;
    this.primed = false; // был ли первый setTarget — с ним shown сразу = target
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
  setTarget(v) {
    this.target = clamp(v, 0, 1);
    // Метр только что создан (перерисовка UI: render()/смена вкладки и т.п.) —
    // сразу встаём на текущий уровень, а не поднимаемся от 0 «рывком».
    if (!this.primed) { this.shown = this.target; this.peak = Math.max(this.peak, this.shown); this.preShown = this.preTarget; this.primed = true; }
  }
  // PRE-fader уровень (вход в канал) — рисуется бледно-голубым под пост-уровнем.
  setPreTarget(v) {
    this.preTarget = clamp(v, 0, 1);
    if (!this.primed) this.preShown = this.preTarget;
  }

  tick() {
    if (!this.wrap.isConnected) { cancelAnimationFrame(this._raf); this.ro.disconnect(); return; }
    // Атака быстро, спад медленно (в долях шкалы за кадр).
    if (this.target >= this.shown) this.shown += (this.target - this.shown) * 0.5;
    else this.shown += (this.target - this.shown) * 0.12;
    // Пик: держим максимум, потом медленно опускаем.
    if (this.shown > this.peak) this.peak = this.shown;
    else this.peak = Math.max(this.shown, this.peak - 0.004);
    if (this.preTarget >= this.preShown) this.preShown += (this.preTarget - this.preShown) * 0.5;
    else this.preShown += (this.preTarget - this.preShown) * 0.12;
    // Не рисуем, если ничего не изменилось (тишина/статика): 23 канваса
    // не тратят рисование каждый rAF-кадр.
    if (this._drawnL == null || Math.abs(this.shown - this._drawnL) > 1e-4
        || Math.abs(this.peak - this._drawnP) > 1e-4
        || Math.abs(this.preShown - (this._drawnPre || 0)) > 1e-4) {
      this._drawnL = this.shown; this._drawnP = this.peak; this._drawnPre = this.preShown;
      this.draw();
    }
    this._raf = requestAnimationFrame(() => this.tick());
  }
  draw() {
    // Визуализация — через View (тема может подменить drawMeter).
    this._drawnL = this.shown; this._drawnP = this.peak;
    meterView().draw(this.g, {
      w: this.w, h: this.h, level: this.shown, peak: this.peak,
      pre: this.preShown, tokens: getTokens(),
    });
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

function renderButton(b, on, onToggle, ctx) {
  const style = b.props.style;
  const btn = el('button', style === 'solo' ? 'solo-btn'
                     : style === 'mute' ? 'mute-btn'
                     : style === 'play' ? 'play-btn'
                     : style === 'rec' ? 'rec-btn' : 'btn');
  btn.textContent = b.props.text || '—';
  // Кнопка-ДЕЙСТВИЕ (не параметр сущности): PLAY / REC мастера. Состояние
  // приходит из ctx.state(псевдо-param), клик уходит в ctx.action(name, btn).
  const act = b.props.action;
  if (act) {
    btn.dataset.action = act;
    if (on) btn.classList.add('on');
    if (ctx?.disabled?.(act)) { btn.disabled = true; btn.classList.add('is-disabled'); }
    btn.addEventListener('click', (e) => {
      e.stopPropagation();
      if (btn.disabled) return;
      ctx?.action?.(act, btn);
    });
    return btn;
  }
  if (on) btn.classList.add('on');
  btn.addEventListener('click', (e) => {
    e.stopPropagation();
    btn.classList.toggle('on');
    if (onToggle) onToggle(btn.classList.contains('on'));
  });
  return btn;
}

function renderToggle(b, on, onToggle) {
  const t = el('div', 'tgl' + (on ? ' on' : ''));
  // --fc наследуется от полосы.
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
  // Тап/клик по клип-лампе — сброс всех clip-флагов (визуал останется
  // до следующего кадра). Без этого сброса пользователь не может погасить
  // залипшую лампу с 10" планшета.
  led.title = 'Clip — click to reset';
  led.style.cursor = 'pointer';
  led.addEventListener('click', () => { fetch('/api/clip/clear', { method: 'POST' }).catch(() => {}); });
  const val = el('span', 'clip-val', '');
  box.append(led, val);
  // Живое значение фейдера (дБ) рядом с клип-LED, как в референсе/UI.html.
  const fv = ctx?.value?.('faderDb');
  const fmt = (db) => (!isFinite(db) || db <= -60) ? '−∞'
    : (db > 0 ? '+' : '') + db.toFixed(1);
  if (typeof fv === 'function') {
    let last = null;
    const tick = () => {
      if (!box.isConnected) return;
      const t = fmt(fv());
      if (t !== last) { last = t; val.textContent = t; }
      requestAnimationFrame(tick);
    };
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
  // --fc наследуется от полосы.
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

function renderPanner(b, value, onChange, ctx, param) {
  // Панорама-ЛИНИЯ: тонкий горизонтальный слайдер (0 в центре), без кноба.
  if (b.props?.line) return renderPanLine(b, value, onChange, ctx, param);
  const wrap = el('div', 'panner-fill panner-col');
  const cv = el('div', 'panner-cv kb-hybrid');
  // SVG-корпус (снизу, статика) + canvas (сверху, дуга/указатель/свечение).
  const canvas = el('canvas', 'panner-knob knob-arc');
  const bodySvg = knobBodySvg({ size: 64, tokens: getTokens() });
  cv.append(bodySvg, canvas);
  // Шкала L/C/R и позиция — как в эталоне (layout-a-reference .pan-scale/.pan-pos).
  const scale = el('div', 'panner-scale');
  ['L', 'C', 'R'].forEach(t => {
    const s = el('span', t === 'C' ? 'lit-center' : 'lit', t);
    scale.appendChild(s);
  });
  const pos = el('div', 'panner-pos', 'C');
  wrap.append(cv, scale, pos);
  let pan = value ?? 0;
  const fmtPan = (p) => Math.abs(p) < 0.02 ? 'C'
    : (p < 0 ? 'L ' + Math.round(-p * 100) : 'R ' + Math.round(p * 100));
  // Размер кноба — квадрат по ширине колонки (как 64-72px в эталоне).
  const sizeTo = (el0) => {
    // Кноб вписываем в ВЫСОТУ блока (блок = кноб + шкала L/C/R + подпись):
    // иначе при коротком блоке кноб вылезал за верх стрипа.
    const room = (wrap.clientHeight || 80);
    const byH = Math.max(28, room - 1.7 * (parseFloat(getComputedStyle(document.documentElement).getPropertyValue('--u')) || 16));
    const side = Math.max(32, Math.min(cv.clientWidth || 64, 72, byH));
    el0.style.width = side + 'px'; el0.style.height = side + 'px';
    return side;
  };
  const draw = () => {
    const side = sizeTo(bodySvg);
    const dpr = Math.max(1, devicePixelRatio || 1);
    canvas.width = Math.round(side * dpr); canvas.height = Math.round(side * dpr);
    canvas.style.width = side + 'px'; canvas.style.height = side + 'px';
    const g = canvas.getContext('2d');
    g.setTransform(dpr, 0, 0, dpr, 0, 0);
    g.clearRect(0, 0, side, side);
    // Дуга/указатель — от центра (pan). Корпус уже в SVG.
    arcView().draw(g, { size: side, frac: (pan + 1) / 2, fromCenter: true,
                        accent: resolveCssColor(cv), tokens: getTokens() });
    pos.textContent = fmtPan(pan);
  };

  queueMicrotask(draw);
  const ro = new ResizeObserver(() => { if (wrap.isConnected) draw(); else ro.disconnect(); });
  ro.observe(cv);
  const onTheme = () => {
    if (!canvas.isConnected) { return; }
    const old = cv.querySelector('svg');
    const svg = knobBodySvg({ size: 64, tokens: getTokens() });
    if (old) cv.replaceChild(svg, old); else cv.prepend(svg);
    draw();
  };
  onTheme.__dead = () => !canvas.isConnected;
  onThemeChange(onTheme);

  let drag = null;
  // Внешнее обновление (правит СОСЕДНИЙ паннер того же параметра).
  const applyExternal = (nv) => {
    if (nv === undefined || nv === null || !isFinite(nv)) return;
    pan = clamp(nv, -1, 1); draw();
  };
  applyExternal.__dead = () => !wrap.isConnected;
  ctrlReg(ctx && ctx.item, param, applyExternal);
  const onMove = (e) => {
    if (!drag || (drag.id !== undefined && e.pointerId !== undefined && e.pointerId !== drag.id)) return;
    pan = clamp(drag.v + (drag.y - e.clientY) / 70, -1, 1);
    draw();
    ctrlBroadcast(ctx && ctx.item, param, pan, applyExternal);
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
  cv.addEventListener('dblclick', (e) => {
    e.stopPropagation();   // не даём двойному клику дойти до стрипа (иначе открывался EDIT)
    pan = 0;
    draw();
    ctrlBroadcast(ctx && ctx.item, param, 0, applyExternal);
    if (onChange) onChange(0);
  });
  return wrap;
}

function renderPanLine(b, value, onChange, ctx, param) {
  const w = el('div', 'pan-line');
  const trk = el('div', 'pan-line-trk');
  const fill = el('div', 'pan-line-fill');
  const kn  = el('div', 'pan-line-kn');
  w.append(trk, fill, kn);
  // --fc наследуется от полосы.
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
  const applyExternal = (nv) => {
    if (nv === undefined || nv === null || !isFinite(nv)) return;
    pan = clamp(nv, -1, 1); layout();
  };
  applyExternal.__dead = () => !w.isConnected;
  ctrlReg(ctx && ctx.item, param, applyExternal);
  const onMove = (e) => {
    if (!drag || (drag.id !== undefined && e.pointerId !== undefined && e.pointerId !== drag.id)) return;
    pan = fromX(e.clientX); layout();
    ctrlBroadcast(ctx && ctx.item, param, pan, applyExternal);
    if (onChange) onChange(pan);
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
    pan = fromX(e.clientX); layout();
    ctrlBroadcast(ctx && ctx.item, param, pan, applyExternal);
    if (onChange) onChange(pan);
    window.addEventListener('pointermove', onMove);
    window.addEventListener('pointerup', onUp);
    window.addEventListener('pointercancel', onUp);
  });
  w.addEventListener('dblclick', (e) => { e.stopPropagation(); pan = 0; layout();
    ctrlBroadcast(ctx && ctx.item, param, 0, applyExternal); if (onChange) onChange(0); });
  return w;
}

function renderName(b, text, color) {
  const n = el('div', 'ch-name');
  n.textContent = text || 'CH';
  // Цвет имени — цвет полосы (--fc), как в эталоне layout-a-reference.
  // Если блоку явно задан другой цвет (не --a1 по умолчанию) — уважаем его.
  n.style.color = (color && color !== '--a1') ? `var(${color})` : 'var(--fc)';
  return n;
}

/* ==========================================================================
   Отрисовка одного блока внутри полосы
   ========================================================================== */

export function renderBlock(screen, b, ctx) {
  const box = el('div', 'block');
  Object.assign(box.style, blockStyle(screen, b));
  // НЕ перебиваем --fc: цвет полосы наследуется. Блоки, которым нужен
  // свой цвет (кноб-accent и т.п.), задают его внутри своего рендера.
  box.dataset.blockId = b.id;
  box.dataset.scope = ctx.scope || 'template';
  if (ctx.zone) box.dataset.zone = ctx.zone;

  const bind = b.bind || {};
  const p = bind.param;

  let inner;
  switch (b.kind) {
    case 'knob':    inner = renderKnob(screen, b, ctx.value?.(p), v => ctx.set?.(p, v)); break;
    case 'fader':   inner = renderFader(b, ctx.value?.(p), v => ctx.set?.(p, v), ctx, p); break;
    case 'meter':
      // Передаём саму функцию: renderMeter сам тянет значение в кадре.
      // Блок с props.chan='L'|'R' — канал стерео-метра (шины/мастер всегда
      // стерео) — берёт свой уровень и маркируется data-chan.
      {
        const ch = b.props?.chan;
        const src = ch === 'L' ? (ctx.levelL || ctx.level)
                  : ch === 'R' ? (ctx.levelR || ctx.level)
                  : (ctx.level || 0);
        // Стерео-канал уже имеет два блока-метра L/R в шаблоне (как у шин) —
        // два бара в одном блоке не рисуем, иначе стерео-канал получал 4 бара.
        const meter = renderMeter(src || 0);
        if (ch) meter.dataset.chan = ch;
        // props.fill: метр заполняет ширину блока (а не 26% от него).
        if (b.props?.fill) meter.classList.add('fill');
        inner = meter;
      }
      break;
    case 'scale':   inner = renderScale(); break;
    case 'button':  inner = renderButton(b, ctx.state?.(b.props?.action || p), on => ctx.toggle?.(p, on), ctx); break;
    case 'toggle':  inner = renderToggle(b, ctx.state?.(p), on => ctx.toggle?.(p, on)); break;
    case 'select':  inner = renderSelect(b); break;
    case 'led':     inner = renderLed(ctx); break;
    case 'label':   inner = renderLabel(b); break;
    case 'slider':  inner = renderSlider(b, v => ctx.set?.(p, v)); break;
    case 'panner':  inner = renderPanner(b, ctx.value?.(p), v => ctx.set?.(p, v), ctx, p); break;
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

export function renderStrip(screen, template, ctx, opts = {}) {
  const strip = el('div', 'strip grid-strip');
  strip.style.position = 'relative';
  strip.style.width = (template.w * gridX(screen)) + 'px';
  // Высота стрипа = высоте шаблона (не уменьшаем: без name тело тянется
  // до самого низа — стрип заполняет всю высоту ленты).
  const H = template.h;
  strip.style.height = (H * gridY(screen)) + 'px';
  strip.style.padding = '0';
  strip.style.setProperty('--fc', `var(${ctx.color || '--a1'})`);

  const gX = gridX(screen), gY = gridY(screen);
  // Скрыть блок имени (имя вынесено в общий ряд чипов внизу).
  // Заодно: name занимал нижнюю полосу (offset 0…2.8u) — убираем её и
  // подтягиваем все bottom-якоря вниз на высоту name, чтобы MUTE и т.п.
  // прижались к новому низу (и не осталось пустого зазора).
  let tpl = template;
  if (opts.hideName) {
    const nameBlk = (template.blocks || []).find(b => b.kind === 'name');
    const nameH = nameBlk ? (nameBlk.h || 2.8) : 0;
    const blocks = (template.blocks || [])
      .filter(b => b.kind !== 'name')
      .map(b => {
        if (b.anchor === 'bottom' && typeof b.offset === 'number' && b.offset >= nameH) {
          return { ...b, offset: b.offset - nameH };
        }
        return b;
      });
    tpl = { ...template, blocks };
  }
  const resolved = resolveStrip(tpl, H);

  // Стерео-метры канала: R-метр (props.stereoOnly) рисуется только
  // у стерео-канала. У моно-канала один L-метр нормальной ширины.
  const isStereoChan = !!(ctx.item && ctx.item.stereo);
  let resolvedEff = resolved;
  if (!isStereoChan) {
    const rEntry = resolved.find(({ b }) => b.props && b.props.stereoOnly);
    if (rEntry) {
      // Моно-канал: один метр — на всю ширину пары L/R (как одиночный
      // широкий метр в UI-скелете), а не узкая 0.5u колонка.
      const lEntry = resolved.find(({ b }) => b.props && b.props.stereoPair);
      resolvedEff = resolved.filter(e => e !== rEntry).map(e => {
        if (e === lEntry) {
          const right = rEntry.b.x + rEntry.b.w;
          return { ...e, b: { ...e.b, w: Math.max(e.b.w, right - e.b.x) } };
        }
        return e;
      });
    }
  }

  // Блоки с props.body (метр/шкала/фейдер) оборачиваем в ОДИН контейнер
  // с отступом (margin) от краёв — они визуально одна группа.
  const MARGIN = 0.18;  // в единицах u
  const bodyItems = resolvedEff.filter(({ b }) => b.props && b.props.body);
  const rest      = resolvedEff.filter(({ b }) => !(b.props && b.props.body));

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
    // overflow:visible — иначе свечение выделения ручки фейдера обрезается
    // внутри группы (эталон не клипает glow). Блоки уже уложены по размеру.
    grp.style.cssText = `position:absolute;left:${minX*gX + m}px;top:${minY*gY + m}px;`
      + `width:${grpW}px;height:${grpH}px;overflow:visible;`;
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
  // Значок стерео-канала (два линкованных входа) вверху справа.
  if (ctx.item && ctx.item.stereo) {
    const st = el('div', 'strip-st-badge', 'ST');
    strip.appendChild(st);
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
    const s = renderStrip(screen, template, ctx, opts.stripOpts || {});
    s.dataset.localIndex = i;
    const ref = `${zone.kind}:${item.id ?? i}`;
    s.dataset.ref = ref;
    // Выделение активной сущности: клик выбирает, EDIT работает с ней.
    if (opts.selectedRef === ref) s.classList.add('selected');
    if (opts.onSelect) {
      s.addEventListener('pointerdown', e => {
        // Не мешаем тянуть фейдер/крутить ручки/панораму внутри полосы.
        if (e.target.closest('.resize-handle, input, canvas, .panner-cv, .pan-line')) return;
        opts.onSelect(ref, item, zone.kind);
      });
    }
    if (opts.onOpen) {
      s.addEventListener('dblclick', e => {
        // Паннер сам обрабатывает dblclick (сброс в центр) — не мешаем.
        // Пропускаем всю зону панорамы (кноб/линия/обёртка), а не только
        // canvas: двойной клик по SVG-корпусу или рамке тоже не должен
        // открывать EDIT.
        if (e.target.closest('.resize-handle, input, .panner-cv, .panner-knob, .panner-fill, .pan-line')) return;
        opts.onOpen(ref, item, zone.kind);
      });
    }
    z.appendChild(s);
  });

  // Добавление сущности — узкая вертикальная кнопка в конце зоны.
  // Мастер — единственный в своём роде, у него ничего не добавляется.
  if (opts.onAdd && zone.kind !== 'master') {
    const add = el('button', 'zone-add', '+');
    add.title = opts.addTitle || 'Add';
    add.addEventListener('click', opts.onAdd);
    z.appendChild(add);
  }
  return z;
}

export { ZONE_KINDS, BLOCK_KINDS, meterClip };
// Для скелет-рендера (renderer-skel.js): те же метры/балестика и fader-law.
export { MeterCanvas, renderMeter, renderScale, faderPosToDb, faderDbToPos, ctrlReg, ctrlBroadcast, el, resolveCssColor };
