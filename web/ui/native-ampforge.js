/* ==========================================================================
   MIX.G — UI нативного AmpForge (гитарная цепочка), раскладка 1:1 с headless.

   三-зонный интерфейс как в AmpForge (tools/clap-web-demo/web), но внутри
   div слота:

     ┌────────────┬──────────────────────────────┐
     │ ПАЛИТРА    │  ПЕДАЛБОРД (цепочка)          │  ← on-педали, гориз. скролл,
     │ (список    │  [Gate][Amp][Delay]…          │    drag&drop со стрелкой
     │  всех      ├──────────────────────────────┤
     │  педалей   │  РЕДАКТОР выбранной педали    │  ← ручки + On/Off
     │  +On/Off)  │  [Drive][Bass][Mid]…          │
     └────────────┴──────────────────────────────┘

   Модель — нативное ядро mixg::dsp::ampforge. У ядра нет отдельных
   position-параметров (порядок обработки фиксирован в DSP), поэтому:
     * «педаль на доске»  == её *_on = 1 (как в headless);
     * порядок на доске   — КЛИЕНТСКИЙ (хранится в localStorage на слот),
       drag&drop меняет визуальный порядок цепочки.
   Значения/переключатели идут в ядро через /api/slot/param (индексы =
   ampparam из AmpForge.h).
   ========================================================================== */

import { el, makeKnob, startSlotMeters, canvasDpr } from './native-controls.js';

/* Секции = педали. Цвета/заголовки — из ui_schema AmpForge (visual parity).
   p — индекс параметра в ядре ampforge. onParam = null у Input (нет on/off). */
const SECTIONS = [
  { id: 'input', title: 'Input', color: '#96a5b9', onParam: null,
    knobs: [{ p: 0, label: 'Gain', min: -24, max: 24, def: 0, unit: 'dB' }] },
  { id: 'gate', title: 'Gate', color: '#f7b14f', onParam: 1,
    knobs: [
      { p: 2, label: 'Threshold', min: -80, max: 0, def: -50, unit: 'dB' },
      { p: 4, label: 'Attack', min: 0.5, max: 50, def: 5, unit: 'ms', log: true },
      { p: 5, label: 'Release', min: 10, max: 1000, def: 150, unit: 'ms', log: true },
      { p: 3, label: 'Range', min: 0, max: 80, def: 40, unit: 'dB' },
    ] },
  { id: 'comp', title: 'Compressor', color: '#4fd0f7', onParam: 6,
    knobs: [
      { p: 7, label: 'Threshold', min: -60, max: 0, def: -18, unit: 'dB' },
      { p: 8, label: 'Ratio', min: 1, max: 20, def: 4, unit: ':1' },
      { p: 9, label: 'Attack', min: 0.5, max: 100, def: 10, unit: 'ms', log: true },
      { p: 10, label: 'Release', min: 10, max: 1000, def: 100, unit: 'ms', log: true },
      { p: 11, label: 'Makeup', min: 0, max: 24, def: 0, unit: 'dB' },
    ] },
  { id: 'distortion', title: 'Distortion', color: '#f7824f', onParam: 12,
    knobs: [
      { p: 13, label: 'Drive', min: 1, max: 30, def: 4, unit: 'x' },
      { p: 14, label: 'Tone', min: 0.05, max: 1, def: 0.5 },
      { p: 15, label: 'Level', min: -24, max: 12, def: 0, unit: 'dB' },
    ] },
  { id: 'amp', title: 'Amp', color: '#f74f4f', onParam: 16,
    knobs: [
      { p: 17, label: 'Drive', min: 0, max: 36, def: 0, unit: 'dB' },
      { p: 18, label: 'Bass', min: -12, max: 12, def: 0, unit: 'dB' },
      { p: 19, label: 'Mid', min: -12, max: 12, def: 0, unit: 'dB' },
      { p: 20, label: 'Treble', min: -12, max: 12, def: 0, unit: 'dB' },
      { p: 21, label: 'Volume', min: -24, max: 12, def: 0, unit: 'dB' },
      { p: 22, label: 'Presence', min: 0, max: 12, def: 0, unit: 'dB' },
    ] },
  { id: 'chorus', title: 'Chorus', color: '#4f8ef7', onParam: 23,
    knobs: [
      { p: 24, label: 'Rate', min: 0.05, max: 5, def: 1, unit: 'Hz', log: true },
      { p: 25, label: 'Depth', min: 0.5, max: 20, def: 5, unit: 'ms' },
      { p: 26, label: 'Mix', min: 0, max: 1, def: 0.5 },
    ] },
  { id: 'delay', title: 'Delay', color: '#5ac0f7', onParam: 27,
    knobs: [
      { p: 28, label: 'Time', min: 10, max: 1500, def: 300, unit: 'ms', log: true },
      { p: 29, label: 'Feedback', min: 0, max: 0.95, def: 0.3 },
      { p: 30, label: 'Mix', min: 0, max: 1, def: 0.3 },
    ] },
  { id: 'reverb', title: 'Reverb', color: '#6f7fe0', onParam: 31,
    knobs: [
      { p: 32, label: 'Room Size', min: 0, max: 1, def: 0.5 },
      { p: 33, label: 'Damping', min: 0, max: 1, def: 0.5 },
      { p: 34, label: 'Mix', min: 0, max: 1, def: 0.3 },
    ] },
];

const secById = Object.fromEntries(SECTIONS.map(s => [s.id, s]));

/* Порядок доски — клиентский, на слот (ядро обрабатывает фикс. порядок). */
const ORDER_KEY = 'mixg.ampforge.order.v1';
function loadOrders() {
  try { return JSON.parse(localStorage.getItem(ORDER_KEY) || '{}'); } catch { return {}; }
}
function saveOrders(o) {
  try { localStorage.setItem(ORDER_KEY, JSON.stringify(o)); } catch { /* ignore */ }
}
function slotKey(kind, ch, slot) { return `${kind}:${ch}:${slot}`; }

/* Короткое имя педали для чипа (как shortLabel/initials в headless). */
function shortLabel(title) {
  const t = (title || '').trim();
  if (!t) return '?';
  const words = t.split(/[\s\-_/]+/).filter(Boolean);
  if (words.length > 1) return words.map(w => w[0]).join('').toUpperCase().slice(0, 4);
  return t.length <= 4 ? t.toUpperCase() : t.slice(0, 4).toUpperCase();
}
function initials(title) {
  const words = (title || '').trim().split(/[\s\-_/]+/).filter(Boolean);
  if (words.length > 1) return words.map(w => w[0]).join('').toUpperCase();
  return words.length ? words[0].slice(0, 2).toUpperCase() : '?';
}

export function renderAmpForge({ params, setParam, onBypass, bypass, kind, ch, slotIdx, host }) {
  const val = (i, def) => {
    const p = params[i];
    return p && Number.isFinite(p.value) ? p.value : def;
  };
  const prm = (i) => params[i] || {};
  const setP = (i, v) => { setParam(i, v); if (params[i]) params[i].value = v; };
  const isOn = (sec) => sec.onParam == null ? true : val(sec.onParam, 0) >= 0.5;

  const orders = loadOrders();
  const key = slotKey(kind, ch, slotIdx);
  // Порядок: сохраняем только id-ы известных секций; отсутствующие дополняем.
  let order = (orders[key] || []).filter(id => secById[id]);
  for (const s of SECTIONS) if (s.onParam != null && !order.includes(s.id)) order.push(s.id);
  const persist = () => { orders[key] = order; saveOrders(orders); };

  let selectedId = null;

  /* ---------- каркас ---------- */
  const card = el('div', 'slot-card native ampforge-card' + (bypass ? ' bypassed' : ''));
  const head = el('div', 'slot-head');
  head.append(el('span', 'slot-name', 'AmpForge'), el('span', 'slot-tag', 'нативный'));
  const grReadout = el('span', 'af-gr', 'GR 0.0 dB');
  head.append(grReadout);
  const bypassBtn = el('button', 'slot-bypass' + (bypass ? ' on' : ''), 'BYPASS');
  bypassBtn.addEventListener('click', () => onBypass?.(!bypass));
  head.append(bypassBtn);
  card.append(head);

  const app = el('div', 'af-app');
  const palette = el('aside', 'af-palette');
  const rightCol = el('div', 'af-right');
  const board = el('section', 'af-board');
  const editor = el('div', 'af-editor');

  palette.append(el('h3', null, 'Педали'));
  rightCol.append(board, editor);
  app.append(palette, rightCol);
  card.append(app);

  /* ---------- палитра ---------- */
  function buildPalette() {
    palette.querySelectorAll('.af-pitem').forEach(n => n.remove());
    for (const sec of SECTIONS) {
      const it = el('div', 'af-pitem' + (isOn(sec) ? ' on' : (sec.onParam != null ? ' offboard' : '')));
      it.dataset.id = sec.id;
      const sw = el('span', 'af-sw'); sw.style.background = sec.color;
      it.append(sw, el('span', 'af-pname', sec.title));
      if (sec.onParam != null) {
        const btn = el('button', 'af-onbtn' + (isOn(sec) ? ' on' : ''), isOn(sec) ? 'ON' : 'OFF');
        btn.title = 'Включить/выключить педаль';
        btn.addEventListener('click', (e) => {
          e.stopPropagation();
          togglePedal(sec.id);
        });
        it.append(btn);
      } else {
        it.append(el('span', 'af-util', 'util'));
      }
      it.addEventListener('click', () => { selectedId = sec.id; renderEditor(); refreshBoard(); });
      palette.append(it);
    }
  }

  /* ---------- доска (цепочка) ---------- */
  const onBoard = () => order.filter(id => { const s = secById[id]; return s && isOn(s); });

  function makeChip(id) {
    const sec = secById[id];
    const chip = el('div', 'af-chip' + (selectedId === id ? ' sel' : ''));
    chip.dataset.id = id;
    chip.style.backgroundColor = sec.color;
    const nm = el('div', 'af-chip-nm');
    const t = el('span', 'af-chip-t', shortLabel(sec.title));
    const pos = el('span', 'af-chip-pos');
    nm.append(t, pos);
    chip.append(nm);
    chip.append(el('span', 'af-chip-led'));
    chip.title = sec.title;
    requestAnimationFrame(() => {
      if (t.scrollWidth > t.clientWidth + 1 && !t.classList.contains('compact')) {
        t.textContent = initials(sec.title); t.classList.add('compact');
      }
    });
    return chip;
  }

  function refreshBoard() {
    board.innerHTML = '';
    const on = onBoard();
    if (!on.length) {
      board.append(el('div', 'af-emptyhint', 'Нет включённых педалей. Включите педаль слева (ON).'));
    } else {
      on.forEach(id => board.append(makeChip(id)));
    }
    // порядковый номер на чипе
    board.querySelectorAll('.af-chip').forEach((c, i) => {
      const pos = c.querySelector('.af-chip-pos'); if (pos) pos.textContent = String(i);
    });
    // палитра отражает on/off
    palette.querySelectorAll('.af-pitem').forEach(it => {
      const sec = secById[it.dataset.id]; if (!sec || sec.onParam == null) return;
      const on = isOn(sec);
      it.classList.toggle('on', on);
      it.classList.toggle('offboard', !on);
      const btn = it.querySelector('.af-onbtn');
      if (btn) { btn.textContent = on ? 'ON' : 'OFF'; btn.classList.toggle('on', on); }
    });
  }

  function turnOn(id) {
    const sec = secById[id]; if (!sec || sec.onParam == null) return;
    setP(sec.onParam, 1);
    if (!order.includes(id)) order.push(id);
    persist(); refreshBoard(); if (selectedId === id) renderEditor();
  }
  function turnOff(id) {
    const sec = secById[id]; if (!sec || sec.onParam == null) return;
    setP(sec.onParam, 0);
    refreshBoard(); if (selectedId === id) renderEditor();
  }
  function togglePedal(id) { isOn(secById[id]) ? turnOff(id) : turnOn(id); }

  function reorderTo(movedId, targetId, before) {
    const from = order.indexOf(movedId), to = order.indexOf(targetId);
    if (from < 0 || to < 0) return;
    order.splice(from, 1);
    let at = order.indexOf(targetId);
    if (before !== true) at += 1;
    order.splice(at, 0, movedId);
    persist(); refreshBoard();
  }

  /* ---------- редактор выбранной педали ---------- */
  function renderEditor() {
    editor.innerHTML = '';
    if (!selectedId || !secById[selectedId]) {
      editor.append(el('div', 'af-emptyhint', 'Нажмите на педаль на доске (или в списке), чтобы её отредактировать.'));
      return;
    }
    const sec = secById[selectedId];
    const on = isOn(sec);
    const eh = el('div', 'af-ehead');
    const badge = el('span', 'af-badge', sec.title);
    badge.style.background = sec.color;
    eh.append(badge);
    if (sec.onParam != null) {
      const tog = el('label', 'af-toggle' + (on ? ' on' : ''));
      tog.append(el('span', 'af-toggle-led'), el('span', 'af-toggle-cap', on ? 'On' : 'Off'));
      tog.addEventListener('click', (e) => { e.preventDefault(); togglePedal(sec.id); });
      eh.append(tog);
    }
    editor.append(eh);

    const wrap = el('div', 'af-eknobs');
    if (sec.onParam != null && !on) { wrap.classList.add('off'); }
    for (const kn of sec.knobs) {
      const p = prm(kn.p);
      const k = makeKnob({
        min: p.min ?? kn.min, max: p.max ?? kn.max,
        value: val(kn.p, kn.def), label: kn.label, unit: p.unit ?? kn.unit ?? '',
        log: kn.log || !!(p.log && p.min > 0), size: 52,
        onChange: (v) => setP(kn.p, v),
      });
      wrap.append(k);
    }
    editor.append(wrap);
  }

  /* ---------- drag&drop по доске (pointer), маркер-стрелка ---------- */
  let drag = null;
  const DRAG_THRESHOLD = 4;
  let marker = null;
  function ensureMarker() {
    if (marker) return marker;
    marker = el('div', 'af-dropmarker');
    marker.innerHTML = '<span class="af-dm-arrow">\u25bc</span><span class="af-dm-line"></span>';
    document.body.appendChild(marker);
    return marker;
  }
  function hideMarker() { if (marker) marker.style.display = 'none'; }
  function updateMarker(gap) {
    const m = ensureMarker();
    if (!gap) { m.style.display = 'none'; return; }
    const r = gap.r, w = 16;
    const x = gap.before ? r.left - 5 : r.right + 5;
    m.style.display = 'flex';
    m.style.left = (x - w / 2) + 'px';
    m.style.top = (r.top - 16) + 'px';
    m.style.height = (r.height + 28) + 'px';
  }

  board.addEventListener('pointerdown', (e) => {
    const chip = e.target.closest && e.target.closest('.af-chip');
    if (!chip) return;
    drag = { id: chip.dataset.id, chip, active: false, pid: e.pointerId,
             x0: e.clientX, y0: e.clientY, moves: 0, target: null, before: null };
    // setPointerCapture может бросить (нет активного указателя — синтетика/край);
    // без capture drag всё равно работает через pointermove на board.
    try { chip.setPointerCapture?.(e.pointerId); } catch { /* ignore */ }
  });

  board.addEventListener('pointermove', (e) => {
    const d = drag;
    if (!d || e.pointerId !== d.pid) return;
    d.moves++;
    if (!d.active) {
      if (Math.abs(e.clientX - d.x0) + Math.abs(e.clientY - d.y0) < DRAG_THRESHOLD) return;
      const r = d.chip.getBoundingClientRect();
      d.active = true;
      d.chip.style.position = 'fixed';
      d.chip.style.left = r.left + 'px'; d.chip.style.top = r.top + 'px';
      d.chip.style.width = r.width + 'px'; d.chip.style.height = r.height + 'px';
      d.chip.style.margin = '0'; d.chip.style.zIndex = '50';
      d.chip.classList.add('dragging');
    }
    d.chip.style.transform = `translate(${e.clientX - d.x0}px,${e.clientY - d.y0}px)`;
    // ближайший «зазор» по клику мыши/пальца
    const cx = e.clientX, cy = e.clientY;
    const others = [...board.querySelectorAll('.af-chip')].filter(c => c !== d.chip);
    let gap = null;
    for (const o of others) {
      const r = o.getBoundingClientRect();
      const dy = Math.max(0, r.top - cy, cy - (r.top + r.height));
      const toLeft = Math.abs(cx - r.left), toRight = Math.abs(cx - r.right);
      const before = toLeft <= toRight;
      const score = (before ? toLeft : toRight) + dy * 2;
      if (!gap || score < gap.score) gap = { o, r, before, score };
    }
    d.target = gap ? gap.o.dataset.id : null;
    d.before = gap ? gap.before : null;
    updateMarker(gap);
  });

  function endDrag(e) {
    const d = drag; if (!d || (e && e.pointerId !== d.pid)) return;
    drag = null;
    hideMarker();
    const cancelled = e && e.type === 'pointercancel';
    for (const p of ['position', 'left', 'top', 'width', 'height', 'margin', 'transform', 'zIndex']) d.chip.style[p] = '';
    d.chip.classList.remove('dragging');
    if (!cancelled && d.active && d.target && d.target !== d.id) {
      reorderTo(d.id, d.target, d.before);
    } else if (!cancelled && d.moves < 3) {
      selectedId = d.id; renderEditor(); refreshBoard();
    }
  }
  board.addEventListener('pointerup', endDrag);
  board.addEventListener('pointercancel', endDrag);

  /* ---------- метры (GR компрессора) ---------- */
  const stopMeters = startSlotMeters(kind, ch, slotIdx, host || card, (meters) => {
    grReadout.textContent = `GR ${(meters?.[0] ?? 0).toFixed(1)} dB`;
  });

  /* ---------- первый рендер ---------- */
  buildPalette();
  refreshBoard();
  renderEditor();

  const origRemove = card.remove.bind(card);
  card.remove = () => {
    stopMeters && stopMeters();
    if (marker && marker.parentNode) marker.parentNode.removeChild(marker);
    origRemove();
  };
  return card;
}
