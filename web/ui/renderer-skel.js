/* ==========================================================================
   MIX.G — скелет-рендер стрипа (UI по эталону web/ui/skeletons/index.html).

   Структура стрипа СТРОГО по скелету (flex-колонка):
     .strip
       > .clip                 (верхний правый угол; .on — клип)
       > .pan > .knob          (панорама, drag по X)
       > .panscale > span×3    (L · C · R)
       > .solo                 (или .playrec > .pb.play/.pb.rec для мастера)
       > .meter-row
            > .mtr > .ch-meter[data-chan]   (сегментный метр: pre/post)
            > .scale > span×11              (шкала dB по fader-law)
            > .fader > .cap                 (plate-ручка, drag по Y)
       > .mute
       > .name

   Контролы используют ТОТ ЖЕ ctx (value/set/state/toggle/action/disabled),
   что и старый renderStrip — дескриптор strip-descriptor.js без изменений.
   Метры (.ch-meter / MeterCanvas) и .clip-led — те же классы, что читает
   applyMeters() в index.html, поэтому метры работают как раньше.
   ========================================================================== */

import { el, MeterCanvas, faderPosToDb, faderDbToPos, ctrlReg, ctrlBroadcast, resolveCssColor } from './renderer.js';
import { knobBodySvg } from './views.js';
import { arcView, getTokens, onThemeChange } from './theme.js';

const clamp = (v, a, b) => Math.max(a, Math.min(b, v));

/* ---------- ПАНОРАМА: кноб как раньше (renderPanner) ----------
   DOM/вид — 1:1 старый:
     .pan-wrap > .panner-fill.panner-col
        > .panner-cv.kb-hybrid > (svg knobBodySvg + canvas·knob-arc)
        > .panner-scale (L · C · R)   .panner-pos («C» / «L 40» / «R 40»)
   Рисование: SVG-корпус (knobBodySvg) + canvas-дуга/указатель (arcView,
   fromCenter:true) по (pan+1)/2. Тяга вверх/вниз (pan += (y0−y)/70),
   двойной клик — центр (0) в движок, dblclick не всплывает к стрипу. */
function buildPan(ctx) {
  const wrap = el('div', 'pan-wrap');
  const fill = el('div', 'panner-fill panner-col');
  const cv = el('div', 'panner-cv kb-hybrid');
  const canvas = el('canvas', 'panner-knob knob-arc');
  const bodySvg = knobBodySvg({ size: 64, tokens: getTokens() });
  cv.append(bodySvg, canvas);
  const scale = el('div', 'panner-scale');
  ['L', 'C', 'R'].forEach(t => {
    const s = el('span', t === 'C' ? 'lit-center' : 'lit', t);
    scale.appendChild(s);
  });
  const pos = el('div', 'panner-pos', 'C');
  fill.append(cv, scale, pos);
  wrap.appendChild(fill);

  let v = clamp(ctx.value?.('pan') ?? 0, -1, 1);
  const fmtPan = (p) => Math.abs(p) < 0.02 ? 'C'
    : (p < 0 ? 'L ' + Math.round(-p * 100) : 'R ' + Math.round(p * 100));
  // Размер кноба — квадрат по ширине колонки (как 64-72px в эталоне).
  const sizeTo = (el0) => {
    const side = Math.max(36, Math.min(cv.clientWidth || 64, 72));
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
    const fc = resolveCssColor(cv);          // цвет канала (--fc)
    arcView().draw(g, { size: side, frac: (v + 1) / 2, fromCenter: true,
                        accent: fc, indicator: fc, tokens: getTokens() });
    pos.textContent = fmtPan(v);
  };
  queueMicrotask(draw);
  const ro = new ResizeObserver(() => { if (fill.isConnected) draw(); else ro.disconnect(); });
  ro.observe(cv);
  const onTheme = () => {
    if (!canvas.isConnected) return;
    const old = cv.querySelector('svg');
    const svg = knobBodySvg({ size: 64, tokens: getTokens() });
    if (old) cv.replaceChild(svg, old); else cv.prepend(svg);
    draw();
  };
  onTheme.__dead = () => !canvas.isConnected;
  onThemeChange(onTheme);

  const applyExternal = (nv) => { if (nv !== undefined && nv !== null && isFinite(nv)) { v = clamp(nv, -1, 1); draw(); } };
  applyExternal.__dead = () => !wrap.isConnected;
  ctrlReg(ctx.item, 'pan', applyExternal);

  let drag = null;
  const onMove = (e) => {
    if (!drag || (drag.id !== undefined && e.pointerId !== undefined && e.pointerId !== drag.id)) return;
    // Вертикальная тяга: 70 px = полный ход (−1..+1); вверх = вправо.
    v = clamp(drag.v + (drag.y - e.clientY) / 70, -1, 1);
    draw();
    ctrlBroadcast(ctx.item, 'pan', v, applyExternal);
    ctx.set?.('pan', v);
  };
  const onUp = () => {
    if (!drag) return;
    drag = null;
    window.removeEventListener('pointermove', onMove);
    window.removeEventListener('pointerup', onUp);
    window.removeEventListener('pointercancel', onUp);
  };
  const start = (e) => {
    if (e.button !== 0 && e.button !== undefined) return;
    e.preventDefault();
    drag = { y: e.clientY, v, id: e.pointerId };
    window.addEventListener('pointermove', onMove);
    window.addEventListener('pointerup', onUp);
    window.addEventListener('pointercancel', onUp);
  };
  cv.addEventListener('pointerdown', start);

  // Двойной клик — в центр. Значение ОБЯЗАТЕЛЬНО уходит в движок.
  wrap.addEventListener('dblclick', (e) => {
    e.stopPropagation();   // не даём двойному клику дойти до стрипа (EDIT)
    v = 0;
    draw();
    ctrlBroadcast(ctx.item, 'pan', 0, applyExternal);
    ctx.set?.('pan', 0);
  });
  return wrap;
}

/* ---------- SOLO / MUTE ---------- */
function buildToggleBtn(kind, onState, onClick) {
  // Классы .solo-btn/.mute-btn — их читает внешний код (applyMuteGroupDom и т.п.);
  // .solo/.mute + .strip-btn — скелет-геометрия (skel.css).
  const b = el('button', 'strip-btn ' + kind + ' ' + kind + '-btn' + (onState ? ' on' : ''));
  b.textContent = kind === 'solo' ? 'SOLO' : 'MUTE';
  b.addEventListener('click', (e) => {
    e.stopPropagation();
    b.classList.toggle('on');                       // оптимистично (как старый рендер)
    onClick(b.classList.contains('on'));
  });
  return b;
}

/* ---------- PLAY | REC (мастер) ---------- */
function buildPlayRec(ctx) {
  const wrap = el('div', 'playrec');
  const mk = (label, cls, action) => {
    const b = el('button', 'pb ' + cls + ' ' + cls + '-btn' + (ctx.state?.(action) ? ' on' : ''));
    b.textContent = label;
    b.dataset.action = action;
    if (ctx.disabled?.(action)) b.disabled = true;
    b.addEventListener('click', (e) => { e.stopPropagation(); if (!b.disabled) ctx.action?.(action, b); });
    return b;
  };
  wrap.append(mk('PLAY', 'play', 'player_play'), mk('REC', 'rec', 'rec_toggle'));
  return wrap;
}

/* ---------- МЕТР + ШКАЛА + ФЕЙДЕР (meter-row) ---------- */
function buildMeterRow(ctx) {
  const row = el('div', 'meter-row');

  // --- метр: сегментный (canvas MeterCanvas; pre — бледно-голубой, post — зелёный).
  // Один .mtr на стрип; у стерео — два (L/R) бок о бок.
  const mtrs = [];
  const addMeter = (chan) => {
    const cell = el('div', 'mtr' + (chan ? ' mtr-' + chan.toLowerCase() : ''));
    const m = el('div', 'ch-meter');
    if (chan) m.dataset.chan = chan;     // applyMeters: 'L' → dbL, 'R' → dbR
    m._meter = new MeterCanvas(m);
    m.style.height = '100%';
    cell.appendChild(m);
    row.appendChild(cell);
    mtrs.push(cell);
  };
  // Стерео-метр — два столбца L/R (как в архивном рендере):
  //   шины/AUX/FX/мастер — всегда стерео; канал — только если item.stereo;
  //   в SEND источник — тот же признак (srcKind/шина).
  // У моно-канала — ОДИН метр на всю ширину (mono-пик, m.db).
  const ek = ctx.kind || ctx.srcKind || 'strip';
  const stereoMeter = !!ctx.item?.stereo || ek === 'bus' || ek === 'fx' || ek === 'master';
  if (stereoMeter) { addMeter('L'); addMeter('R'); } else { addMeter(''); }

  // --- шкала dB (позиции по fader-law — совпадают с ручкой)
  const scale = el('div', 'scale');
  [[10,'+10'],[6,'+6'],[2,'+2'],[0,'0'],[-2,'−2'],[-6,'−6'],[-10,'−10'],
   [-20,'−20'],[-30,'−30'],[-40,'−40'],[-60,'−∞']].forEach(([db, lab]) => {
    const s = el('span', null, lab);
    s.style.top = ((1 - faderDbToPos(db)) * 100) + '%';
    scale.appendChild(s);
  });
  row.appendChild(scale);

  // --- фейдер: плоский трек + plate-ручка, drag по Y.
  const fader = el('div', 'fader');
  const cap = el('div', 'cap');
  fader.appendChild(cap);
  row.appendChild(fader);

  let v = ctx.value?.('faderDb') ?? 0;
  const fmtDb = (db) => (!isFinite(db) || db <= -60) ? '−∞' : (db > 0 ? '+' : '') + db.toFixed(1);
  const val = el('div', 'fval');
  fader.appendChild(val);
  // Геометрия капа — как в прежней теме ZED (archiv, .fader-cap — КРУГЛЫЙ):
  //   capH = clamp(20, H*0.11, 56) — диаметр круга; ход фейдера в [pad, H-pad],
  //   pad=10; cap.top = y - capH/2 (центр круга на y). Размер в ширину —
  //   из CSS (aspect-ratio 1, 2.2u), но не больше колонки фейдера.
  const PAD = 10;
  const capGeom = () => {
    const H = fader.clientHeight || 200;
    const W = fader.clientWidth || 44;
    // Диаметр: как в ZED (H*0.11), но не больше колонки фейдера (−2px запаса)
    // и не меньше 20px.
    const d = Math.max(20, Math.min(56, H * 0.11, Math.max(20, W - 2)));
    return { H, capH: d, usable: Math.max(1, H - 2 * PAD) };
  };
  const setView = () => {
    const { capH, usable } = capGeom();
    const frac = 1 - faderDbToPos(v);                   // 0 сверху … 1 снизу
    const y = PAD + frac * usable;
    cap.style.height = capH + 'px';
    cap.style.width = capH + 'px';
    cap.style.top = (y - capH / 2) + 'px';
    val.textContent = fmtDb(v) + ' dB';
    val.style.top = (y - capH / 2) + 'px';
  };
  const applyExternal = (nv) => { if (nv !== undefined && nv !== null && isFinite(nv)) { v = nv; setView(); } };
  applyExternal.__dead = () => !cap.isConnected;
  ctrlReg(ctx.item, 'faderDb', applyExternal);
  setView();
  window.addEventListener('resize', setView);
  window.addEventListener('mixg-relayout', setView);
  // До вставки в DOM высота фейдера = 0 → capH/PAD считаются по фолбэку.
  // Пересчитать, когда элемент получил размер (ZED-геометрия капа).
  requestAnimationFrame(setView);
  try { const ro = new ResizeObserver(() => { if (fader.isConnected) setView(); else ro.disconnect(); }); ro.observe(fader); } catch (e) {}

  let drag = null;
  const onMove = (e) => {
    if (!drag || (drag.id !== undefined && e.pointerId !== undefined && e.pointerId !== drag.id)) return;
    const r = fader.getBoundingClientRect();
    const frac = clamp((e.clientY - r.top - PAD) / Math.max(1, r.height - 2 * PAD), 0, 1);
    v = faderPosToDb(1 - frac);
    if (!isFinite(v)) v = -60;
    setView();
    ctrlBroadcast(ctx.item, 'faderDb', v, applyExternal);
    ctx.set?.('faderDb', v);
  };
  const onUp = () => {
    if (!drag) return;
    drag = null;
    fader.classList.remove('dragging');
    window.removeEventListener('pointermove', onMove);
    window.removeEventListener('pointerup', onUp);
    window.removeEventListener('pointercancel', onUp);
  };
  const startDrag = (e) => {
    if (e.button !== 0 && e.button !== undefined) return;
    e.preventDefault();
    drag = { id: e.pointerId };
    fader.classList.add('dragging');
    window.addEventListener('pointermove', onMove);
    window.addEventListener('pointerup', onUp);
    window.addEventListener('pointercancel', onUp);
    onMove(e);
  };
  cap.addEventListener('pointerdown', startDrag);

  return row;
}

/* ---------- СТРИП ---------- */
/**
 * @param ctx — из makeMixCtx / makeSendCtx (value/set/state/toggle/action/disabled)
 * @param opts — { sel?, master?, hideName?, title? }
 */
export function renderStripSkel(ctx, opts = {}) {
  const master = !!opts.master;
  const strip = el('div', 'strip skel-strip' + (opts.sel ? ' sel' : '') + (master ? ' master' : ''));
  strip.style.setProperty('--fc', `var(${ctx.color || '--a1'})`);
  strip.dataset.zone = ctx.zone || (master ? 'master' : 'channels');
  if (ctx.item && ctx.item.id != null) strip.dataset.stripId = String(ctx.item.id);

  // клип-индикатор (класс clip-led — читает setClipLed в index.html)
  const clip = el('span', 'clip clip-led');
  strip.appendChild(clip);

  // Бейдж состояния (как .strip-st-badge у стерео-канала): канал в стерео — «ST».
  // opts.badge задаёт index.html (там известен item.stereo).
  if (opts.badge) {
    const b = el('div', 'strip-st-badge', opts.badge);
    b.title = opts.badgeTitle || opts.badge;
    strip.appendChild(b);
  }

  // opts.noPan — без панорамы (распорка той же высоты).
  if (!opts.noPan) strip.appendChild(buildPan(ctx));
  else strip.appendChild(el('div', 'strip-spacer-pan'));

  if (master) {
    strip.appendChild(buildPlayRec(ctx));
  } else if (!opts.noSolo) {
    strip.appendChild(buildToggleBtn('solo', !!ctx.state?.('solo'),
      (on) => ctx.toggle?.('solo', on)));
  } else {
    // Без SOLO — распорка высотой кнопки (сохранить ритм зон).
    strip.appendChild(el('div', 'strip-spacer-btn'));
  }

  strip.appendChild(buildMeterRow(ctx));

  strip.appendChild(buildToggleBtn('mute', !!ctx.state?.('mute'),
    (on) => ctx.toggle?.('mute', on)));

  if (!opts.hideName) {
    const nm = el('div', 'name', ctx.title?.() || 'CH');
    strip.appendChild(nm);
  }
  return strip;
}
