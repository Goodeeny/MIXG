/* ==========================================================================
   MIX.G — общие компоненты контрольной поверхности.
   Извлечено из approved-референса (livemixer/.refs/ui-reference-approved.html):
   кноб, фейдер, слайдер, полоса канала, кнопка, метр, индикатор.

   Все компоненты — фабрики, возвращающие { el, value, set…, onChange }.
   Это же API станет основой конструктора: каждый компонент — блок,
   у которого есть геометрия и цвет в CSS-переменных.
   ========================================================================== */

const cssv = (n) => getComputedStyle(document.documentElement).getPropertyValue(n).trim();
const A = (i) => cssv('--a' + ((i % 8) + 1));
const clamp = (v, a, b) => v < a ? a : v > b ? b : v;

/* --------------------------------------------------------------------------
   КНОБ — крутилка с дугой, drag/колесо/двойной-клик по центру.
   opts: label, min, max, value, def, log, step, fmt, size, color
   -------------------------------------------------------------------------- */
function drawKnob(cv, o) {
  const dpr = Math.max(1, devicePixelRatio || 1), size = o.size;
  if (cv.width !== size * dpr) {
    cv.width = size * dpr; cv.height = size * dpr;
    cv.style.width = size + 'px'; cv.style.height = size + 'px';
  }
  const g = cv.getContext('2d'); g.setTransform(dpr, 0, 0, dpr, 0, 0);
  g.clearRect(0, 0, size, size);
  const cx = size / 2, cy = size / 2, R = size / 2 - 6;
  const a0 = Math.PI * 0.75, a1 = Math.PI * 2.25, ang = a0 + (a1 - a0) * o.n;

  const outer = g.createLinearGradient(0, 0, 0, size);
  outer.addColorStop(0, '#454b57'); outer.addColorStop(.45, '#2a2e38'); outer.addColorStop(1, '#0e1014');
  g.beginPath(); g.arc(cx, cy, R, 0, 7); g.fillStyle = outer; g.fill();
  g.beginPath(); g.arc(cx, cy, R - 0.6, Math.PI * 1.05, Math.PI * 1.95);
  g.strokeStyle = 'rgba(255,255,255,.14)'; g.lineWidth = 1.2; g.stroke();
  g.beginPath(); g.arc(cx, cy, R - 2, a0, a1);
  g.strokeStyle = '#14161b'; g.lineWidth = 4.5; g.lineCap = 'round'; g.stroke();
  g.beginPath(); g.arc(cx, cy, R - 2, a0, ang);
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

function makeKnob(opts) {
  const st = {
    min: opts.min ?? 0, max: opts.max ?? 1,
    log: !!opts.log && (opts.min > 0), step: opts.step || 0, value: opts.value ?? 0
  };
  const toNorm = v => st.log ? Math.log(v / st.min) / Math.log(st.max / st.min)
                             : (v - st.min) / (st.max - st.min);
  const fromNorm = n => {
    n = clamp(n, 0, 1);
    let v = st.log ? st.min * Math.pow(st.max / st.min, n) : st.min + n * (st.max - st.min);
    if (st.step) v = Math.round(v / st.step) * st.step;
    return clamp(v, st.min, st.max);
  };
  const fmt = opts.fmt || (v => String(+v.toFixed(2)));

  const wrap = document.createElement('div'); wrap.className = 'knobw';
  const name = document.createElement('div'); name.className = 'knob-name';
  name.textContent = opts.label || '';
  const cv = document.createElement('canvas');
  cv.className = 'knob' + ((opts.size || 92) > 92 ? ' lg' : '');
  const val = document.createElement('div'); val.className = 'knob-val';
  wrap.append(name, cv, val);

  let onChange = null;
  const obj = {
    el: wrap,
    get value() { return st.value; },
    set value(v) { st.value = clamp(v, st.min, st.max); redraw(); },
    set ref(v) { st.value = v; redraw(true); }
  };
  obj.onChange = fn => { onChange = fn; };

  function redraw(silent) {
    drawKnob(cv, { size: opts.size || 92, n: clamp(toNorm(st.value), 0, 1), color: opts.color });
    val.textContent = fmt(st.value);
    if (!silent && onChange) onChange(st.value);
  }

  let drag = null;
  cv.addEventListener('pointerdown', e => {
    e.preventDefault();
    try { cv.setPointerCapture(e.pointerId); } catch (_) {}
    drag = { y: e.clientY, n: toNorm(st.value) };
    cv.classList.add('drag');
  });
  cv.addEventListener('pointermove', e => {
    if (!drag) return;
    const k = e.shiftKey ? 0.25 : 1;
    st.value = fromNorm(drag.n + (drag.y - e.clientY) / 140 * k);
    redraw();
  });
  const stop = e => {
    if (!drag) return;
    drag = null; cv.classList.remove('drag');
    try { cv.releasePointerCapture(e.pointerId); } catch (_) {}
  };
  cv.addEventListener('pointerup', stop);
  cv.addEventListener('pointercancel', stop);
  cv.addEventListener('wheel', e => {
    e.preventDefault();
    st.value = fromNorm(toNorm(st.value) + (e.deltaY < 0 ? 1 : -1) * (e.shiftKey ? 0.005 : 0.02));
    redraw();
  }, { passive: false });
  cv.addEventListener('dblclick', () => { st.value = opts.def ?? st.min; redraw(); });

  redraw(true);
  return obj;
}

/* --------------------------------------------------------------------------
   ФЕЙДЕР — вертикальный, со шкалой dB и «крышкой» (cap).
   -------------------------------------------------------------------------- */
function makeFader(opts) {
  const st = { min: opts.min ?? -60, max: opts.max ?? 10, value: opts.value ?? 0 };
  const H = opts.height || 340, pad = 10, usable = H - 2 * pad, capH = 58;

  const wrap = document.createElement('div');
  const f = document.createElement('div');
  f.className = 'fader';
  f.style.cssText = `--fc:${opts.color};height:${H}px`;
  f.innerHTML =
    `<div class="fader-val"></div>
     <div class="fader-track"></div>
     <div class="fader-fill"></div>
     <div class="fader-zero"></div>
     <div class="fader-cap"></div>
     <div class="fader-ticks"></div>`;
  const valEl = f.querySelector('.fader-val');
  const fill = f.querySelector('.fader-fill');
  const zero = f.querySelector('.fader-zero');
  const cap = f.querySelector('.fader-cap');
  const ticks = f.querySelector('.fader-ticks');

  [[10, '+10'], [6, '+6'], [2, '+2'], [0, '0'], [-2, '−2'], [-6, '−6'], [-10, '−10'],
   [-20, '−20'], [-30, '−30'], [-40, '−40'], [-60, '−∞']].forEach(([db, lab]) => {
    const i = document.createElement('i');
    i.style.top = ((10 - db) / 70 * 100) + '%';
    if (db === 0 || db === 10 || db === -60) i.className = 'major';
    i.textContent = lab;
    ticks.appendChild(i);
  });
  zero.style.top = (pad + (10 / 70) * usable - 1) + 'px';

  let onChange = null;
  const frac = () => clamp((st.max - st.value) / (st.max - st.min), 0, 1);

  function layout(silent) {
    const y = pad + frac() * usable;
    cap.style.top = (y - capH / 2) + 'px';
    fill.style.top = (y + capH / 2 - 2) + 'px';
    fill.style.bottom = '2px';
    valEl.textContent = (st.value <= st.min) ? '−∞'
      : (st.value > 0 ? '+' : '') + st.value.toFixed(1) + ' dB';
    if (!silent && onChange) onChange(st.value);
  }

  let drag = null;
  cap.addEventListener('pointerdown', e => {
    e.preventDefault();
    try { cap.setPointerCapture(e.pointerId); } catch (_) {}
    const r = f.getBoundingClientRect();
    drag = { off: (e.clientY - r.top) - (pad + frac() * usable) };
    cap.classList.add('drag');
  });
  cap.addEventListener('pointermove', e => {
    if (!drag) return;
    const r = f.getBoundingClientRect();
    const ff = clamp((e.clientY - r.top - drag.off - pad) / usable, 0, 1);
    st.value = st.max - ff * (st.max - st.min);
    layout();
  });
  const stop = e => {
    if (!drag) return;
    drag = null; cap.classList.remove('drag');
    try { cap.releasePointerCapture(e.pointerId); } catch (_) {}
  };
  cap.addEventListener('pointerup', stop);
  cap.addEventListener('pointercancel', stop);
  cap.addEventListener('wheel', e => {
    e.preventDefault();
    st.value = clamp(st.value + (e.deltaY < 0 ? 0.5 : -0.5), st.min, st.max);
    layout();
  }, { passive: false });
  cap.addEventListener('dblclick', () => { st.value = 0; layout(); });

  wrap.appendChild(f);
  if (opts.label) {
    const c = document.createElement('div'); c.className = 'cap'; c.textContent = opts.label;
    wrap.appendChild(c);
  }

  const obj = {
    el: wrap,
    get value() { return st.value; },
    set value(v) { st.value = clamp(v, st.min, st.max); layout(); },
    set ref(v) { st.value = v; layout(true); }
  };
  obj.onChange = fn => { onChange = fn; };
  layout(true);
  return obj;
}

/* --------------------------------------------------------------------------
   КНОПКА / ПЕРЕКЛЮЧАТЕЛЬ / ЧЕКБОКС
   -------------------------------------------------------------------------- */
function makeButton(label, kind) {
  const b = document.createElement('button');
  b.className = 'btn' + (kind ? ' ' + kind : '');
  b.textContent = label;
  b.addEventListener('click', () => b.classList.toggle('on'));
  return { el: b, get on() { return b.classList.contains('on'); },
           set on(v) { b.classList.toggle('on', !!v); },
           onChange(fn) { b.addEventListener('click', () => fn(b.classList.contains('on'))); } };
}

function makeToggle(on) {
  const w = document.createElement('label'); w.className = 'toggle';
  const i = document.createElement('input'); i.type = 'checkbox'; i.checked = !!on;
  const s = document.createElement('span');
  w.append(i, s);
  return { el: w, get on() { return i.checked; },
           onChange(fn) { i.addEventListener('change', () => fn(i.checked)); } };
}

/* --------------------------------------------------------------------------
   МЕТР (столбик уровня + клип-лампочка)
   -------------------------------------------------------------------------- */
function makeMeter(height, color) {
  const m = document.createElement('div'); m.className = 'meter';
  m.style.height = height + 'px';
  const bar = document.createElement('div'); bar.className = 'meter-bar';
  bar.style.background = color || 'linear-gradient(0deg,#2f9e44,#8ce99a)';
  m.appendChild(bar);
  return {
    el: m,
    setLevel(v) { bar.style.height = (Math.max(0, Math.min(1, v)) * 100) + '%'; }
  };
}

/* --------------------------------------------------------------------------
   ПОЛОСА КАНАЛА — вертикальный блок: панорама, клип, [метр|шкала|фейдер],
   MUTE + имя. Параметры: name, value, color, height.
   -------------------------------------------------------------------------- */
function makeChannelStrip(opts) {
  const H = opts.height || 320;
  const color = opts.color || A(0);
  const strip = document.createElement('div');
  strip.className = 'strip';

  // --- панорама ---
  const panWrap = document.createElement('div'); panWrap.className = 'pan-wrap';
  const panCv = document.createElement('canvas'); panCv.className = 'pan-knob';
  const panPos = document.createElement('div'); panPos.className = 'pan-pos';
  let panVal = 0;
  const drawPan = () => {
    const size = 64, dpr = Math.max(1, devicePixelRatio || 1);
    if (panCv.width !== size * dpr) {
      panCv.width = size * dpr; panCv.height = size * dpr;
      panCv.style.width = size + 'px'; panCv.style.height = size + 'px';
    }
    const g = panCv.getContext('2d');
    g.setTransform(dpr, 0, 0, dpr, 0, 0); g.clearRect(0, 0, size, size);
    const cx = size / 2, cy = size / 2, R = size / 2 - 5;
    const a0 = Math.PI * 0.75, a1 = Math.PI * 2.25, mid = (a0 + a1) / 2;
    const ang = a0 + (a1 - a0) * ((panVal + 1) / 2);
    const outer = g.createLinearGradient(0, 0, 0, size);
    outer.addColorStop(0, '#454b57'); outer.addColorStop(.45, '#2a2e38'); outer.addColorStop(1, '#0e1014');
    g.beginPath(); g.arc(cx, cy, R, 0, 7); g.fillStyle = outer; g.fill();
    g.beginPath(); g.arc(cx, cy, R - 2, a0, a1);
    g.strokeStyle = '#14161b'; g.lineWidth = 3.5; g.lineCap = 'round'; g.stroke();
    g.beginPath(); g.arc(cx, cy, R - 2, Math.min(mid, ang), Math.max(mid, ang));
    g.strokeStyle = color; g.lineWidth = 3.5;
    g.shadowColor = color; g.shadowBlur = 6; g.stroke(); g.shadowBlur = 0;
    const body = g.createRadialGradient(cx - R * .32, cy - R * .38, 1, cx, cy, R * .78);
    body.addColorStop(0, '#3c4250'); body.addColorStop(.5, '#242731'); body.addColorStop(1, '#13151a');
    g.beginPath(); g.arc(cx, cy, R * .78, 0, 7); g.fillStyle = body; g.fill();
    g.beginPath(); g.moveTo(cx, cy);
    g.lineTo(cx + Math.cos(ang) * (R * .72), cy + Math.sin(ang) * (R * .72));
    g.strokeStyle = color; g.lineWidth = 2.6; g.lineCap = 'round'; g.stroke();
    panPos.textContent = Math.abs(panVal) < 0.02 ? 'C'
      : (panVal < 0 ? 'L ' + Math.round(-panVal * 100) : 'R ' + Math.round(panVal * 100));
  };
  drawPan();
  let panDrag = null;
  panCv.addEventListener('pointerdown', e => {
    e.preventDefault();
    try { panCv.setPointerCapture(e.pointerId); } catch (_) {}
    panDrag = { y: e.clientY, v: panVal };
  });
  panCv.addEventListener('pointermove', e => {
    if (!panDrag) return;
    panVal = clamp(panDrag.v + (panDrag.y - e.clientY) / 70, -1, 1);
    drawPan();
  });
  const panStop = e => {
    if (!panDrag) return;
    panDrag = null;
    try { panCv.releasePointerCapture(e.pointerId); } catch (_) {}
  };
  panCv.addEventListener('pointerup', panStop);
  panCv.addEventListener('pointercancel', panStop);
  panCv.addEventListener('dblclick', () => { panVal = 0; drawPan(); });

  const solo = document.createElement('button');
  solo.className = 'solo-btn';
  solo.textContent = 'SOLO';
  solo.addEventListener('click', () => solo.classList.toggle('on'));

  const panScale = document.createElement('div'); panScale.className = 'pan-scale';
  [-1, -0.5, 0, 0.5, 1].forEach((p, i) => {
    const t = document.createElement('span');
    if (i % 2 === 0) { t.textContent = ['L', 'C', 'R'][i / 2]; t.classList.add('lit'); }
    panScale.appendChild(t);
  });
  panWrap.append(panCv, panScale, panPos, solo);
  strip.appendChild(panWrap);

  // --- клип ---
  const clipRow = document.createElement('div'); clipRow.className = 'clip-row';
  const clip = document.createElement('div'); clip.className = 'clip-led';
  clipRow.appendChild(clip);
  strip.appendChild(clipRow);

  // --- тело: метр | шкала | фейдер ---
  const body = document.createElement('div'); body.className = 'strip-body';
  const meter = document.createElement('div'); meter.className = 'ch-meter';
  meter.style.height = H + 'px';
  meter.innerHTML = '<div class="ch-meter-bar" style="height:0%"></div>';
  body.appendChild(meter);

  const scale = document.createElement('div'); scale.className = 'ch-scale';
  scale.style.height = H + 'px';
  [[10, '+10'], [6, '+6'], [2, '+2'], [0, '0'], [-2, '−2'], [-6, '−6'], [-10, '−10'],
   [-20, '−20'], [-30, '−30'], [-40, '−40'], [-60, '−∞']].forEach(([db, lab]) => {
    const i = document.createElement('i');
    i.style.top = ((10 - db) / 70 * 100) + '%';
    if (db === 0 || db === 10 || db === -60) i.className = 'major';
    const sp = document.createElement('span'); sp.textContent = lab; i.appendChild(sp);
    scale.appendChild(i);
  });
  body.appendChild(scale);

  const f = makeFader({ value: opts.value, color, height: H });
  f.el.querySelector('.fader-ticks').style.display = 'none';
  body.appendChild(f.el);
  strip.appendChild(body);

  // --- MUTE + имя ---
  const head = document.createElement('div');
  head.className = 'strip-head';
  head.style.flexDirection = 'column';
  head.style.gap = '0';
  const mute = document.createElement('button');
  mute.className = 'mute-btn';
  mute.textContent = 'MUTE';
  mute.addEventListener('click', () => {
    mute.classList.toggle('on');
    strip.querySelector('.ch-meter').style.opacity = mute.classList.contains('on') ? '0.35' : '';
  });
  const nameEl = document.createElement('div');
  nameEl.className = 'ch-name';
  nameEl.textContent = opts.name || 'CH';
  nameEl.style.color = color;
  head.append(mute, nameEl);
  strip.appendChild(head);

  return {
    el: strip, meter, fader: f, clip, muteBtn: mute, soloBtn: solo,
    setLevel(v) {
      const f2 = Math.max(0.02, Math.min(1, v));
      meter.querySelector('.ch-meter-bar').style.height = (f2 * 100) + '%';
      if (f2 > 0.95) {
        clip.classList.add('on');
        clearTimeout(clip._t);
        clip._t = setTimeout(() => clip.classList.remove('on'), 900);
      }
    }
  };
}

/* --------------------------------------------------------------------------
   ГОРИЗОНТАЛЬНАЯ ПОЛОСА — та же сущность, но строкой (вариант «микшер-строки»).
   -------------------------------------------------------------------------- */
function makeChannelRow(opts) {
  const color = opts.color || A(0);
  const row = document.createElement('div');
  row.className = 'chrow';
  row.style.setProperty('--fc', color);

  const name = document.createElement('div');
  name.className = 'chrow-name';
  name.textContent = opts.name || 'CH';
  name.style.color = color;

  const meter = makeRowMeter(`linear-gradient(90deg,#2f9e44,${color})`);

  const fader = makeFader({ value: opts.value, color, height: 56 });
  fader.el.querySelector('.fader-ticks').style.display = 'none';
  fader.el.classList.add('chrow-fader');

  const solo = makeButton('SOLO', 'solo');
  const mute = makeButton('MUTE', 'mute');
  const pan = makeKnob({ label: 'PAN', min: -100, max: 100, value: 0, def: 0,
                         color, size: 44,
                         fmt: v => Math.abs(v) < 2 ? 'C'
                              : (v < 0 ? 'L' + Math.round(-v) : 'R' + Math.round(v)) });

  row.append(name, pan.el, meter.el, fader.el, solo.el, mute.el);
  return { el: row, setLevel: meter.setLevel, fader, muteBtn: mute.el, soloBtn: solo.el };
}

/* Горизонтальный метр для строки: заполняется по ширине. */
function makeRowMeter(color) {
  const m = document.createElement('div');
  m.className = 'meter chrow-meter';
  const bar = document.createElement('div'); bar.className = 'meter-bar';
  bar.style.background = color;
  m.appendChild(bar);
  return {
    el: m,
    setLevel(v) { bar.style.width = (Math.max(0, Math.min(1, v)) * 100) + '%'; }
  };
}
