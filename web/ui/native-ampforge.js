/* ==========================================================================
   MIX.G — UI нативного AmpForge (гитарная цепочка), 1:1 с headless.

   Раскладка внутри div слота:
     ┌────────────┬────────────────────────────────┐
     │ УТИЛИТЫ    │  ПЕДАЛБОРД (цепочка, скролл)     │  ← on-педали
     │ Input(+метр)│  [Gate][Amp][Delay]…            │    drag&drop → *_position
     │ Tuner      ├────────────────────────────────┤
     │ ─────────  │  РЕДАКТОР выбранной педали       │  ← bypass + ручки
     │ ПЕДАЛИ     │  [Drive][Bass][Mid]…            │
     │ (19 шт)    │                                  │
     └────────────┴────────────────────────────────┘

   Модель — нативное ядро mixg::dsp::ampforge. Порядок завязан на реальный
   DSP: у каждой педали есть *_position, ядро сортирует секции по нему.
   Поэтому drag&drop переставляет реальный порядок обработки сигнала.

   Все скроллы — только мышью/свайпом (без видимых полос).
   ========================================================================== */

import { el, makeKnob, canvasDpr, KNOB_SIZE } from './native-controls.js';

/* 19 педалей + on/bypass/position индексы (совпадают с AmpForge.h). */
const PEDALS = [
  { id: 'gate', title: 'Gate', color: '#f7b14f', on: 0, bypass: 51, pos: 1,
    knobs: [
      { p: 2, label: 'Threshold', min: -80, max: 0, def: -50, unit: 'dB' },
      { p: 3, label: 'Attack', min: 0.5, max: 50, def: 5, unit: 'ms', log: true },
      { p: 4, label: 'Release', min: 10, max: 1000, def: 150, unit: 'ms', log: true },
      { p: 71, label: 'Range', min: 0, max: 80, def: 40, unit: 'dB' } ] },
  { id: 'comp', title: 'Compressor', color: '#4fd0f7', on: 5, bypass: 52, pos: 6,
    knobs: [
      { p: 7, label: 'Threshold', min: -60, max: 0, def: -18, unit: 'dB' },
      { p: 8, label: 'Ratio', min: 1, max: 20, def: 4, unit: ':1' },
      { p: 9, label: 'Attack', min: 0.5, max: 100, def: 10, unit: 'ms', log: true },
      { p: 10, label: 'Release', min: 10, max: 1000, def: 100, unit: 'ms', log: true },
      { p: 11, label: 'Makeup', min: 0, max: 24, def: 0, unit: 'dB' } ] },
  { id: 'wah', title: 'Wah', color: '#c04ff7', on: 12, bypass: 53, pos: 13,
    knobs: [
      { p: 14, label: 'Pedal', min: 0, max: 1, def: 0.5 },
      { p: 15, label: 'Resonance', min: 0.5, max: 10, def: 3, unit: 'Q' } ] },
  { id: 'screamer', title: 'Screamer', color: '#f74f6b', on: 16, bypass: 54, pos: 17,
    knobs: [
      { p: 18, label: 'Drive', min: 1, max: 20, def: 1, unit: 'x' },
      { p: 19, label: 'Tone', min: 0.05, max: 1, def: 0.5 },
      { p: 20, label: 'Level', min: -24, max: 12, def: 0, unit: 'dB' } ] },
  { id: 'distortion', title: 'Distortion', color: '#f7824f', on: 60, bypass: 65, pos: 61,
    knobs: [
      { p: 62, label: 'Drive', min: 1, max: 30, def: 4, unit: 'x' },
      { p: 63, label: 'Tone', min: 0.05, max: 1, def: 0.5 },
      { p: 64, label: 'Level', min: -24, max: 12, def: 0, unit: 'dB' } ] },
  { id: 'nam', title: 'NAM', color: '#5ae08c', on: 78, bypass: 83, pos: 79,
    knobs: [
      { p: 80, label: 'Input Trim', min: -24, max: 24, def: 0, unit: 'dB' },
      { p: 81, label: 'Output', min: -24, max: 12, def: 0, unit: 'dB' },
      { p: 82, label: 'Mix', min: 0, max: 1, def: 1 } ] },
  { id: 'amp', title: 'Amp', color: '#f74f4f', on: 84, bypass: 85, pos: 21,
    knobs: [
      { p: 22, label: 'Drive', min: 0, max: 36, def: 0, unit: 'dB' },
      { p: 23, label: 'Bass', min: -12, max: 12, def: 0, unit: 'dB' },
      { p: 24, label: 'Mid', min: -12, max: 12, def: 0, unit: 'dB' },
      { p: 25, label: 'Treble', min: -12, max: 12, def: 0, unit: 'dB' },
      { p: 26, label: 'Volume', min: -24, max: 12, def: 0, unit: 'dB' },
      { p: 107, label: 'Presence', min: 0, max: 12, def: 0, unit: 'dB' } ] },
  { id: 'cabinet', title: 'Cabinet', color: '#b58b5a', on: 66, bypass: 70, pos: 67,
    knobs: [
      { p: 68, label: 'Mix', min: 0, max: 1, def: 1 },
      { p: 69, label: 'Level', min: -24, max: 12, def: 0, unit: 'dB' } ] },
  { id: 'eq', title: 'EQ', color: '#8ea2ff', on: 98, bypass: 106, pos: 99,
    knobs: [
      { p: 100, label: 'Low Freq', min: 40, max: 500, def: 100, unit: 'Hz', log: true },
      { p: 101, label: 'Low Gain', min: -15, max: 15, def: 0, unit: 'dB' },
      { p: 102, label: 'Mid Freq', min: 200, max: 5000, def: 800, unit: 'Hz', log: true },
      { p: 103, label: 'Mid Gain', min: -15, max: 15, def: 0, unit: 'dB' },
      { p: 104, label: 'High Freq', min: 1000, max: 12000, def: 3000, unit: 'Hz', log: true },
      { p: 105, label: 'High Gain', min: -15, max: 15, def: 0, unit: 'dB' } ] },
  { id: 'deesser', title: 'De-esser', color: '#4ff7c0', on: 92, bypass: 97, pos: 93,
    knobs: [
      { p: 94, label: 'Frequency', min: 1000, max: 16000, def: 6000, unit: 'Hz', log: true },
      { p: 95, label: 'Threshold', min: -60, max: 0, def: -30, unit: 'dB' },
      { p: 96, label: 'Reduction', min: 0, max: 24, def: 12, unit: 'dB' } ] },
  { id: 'autotune', title: 'Autotune', color: '#e08cff', on: 86, bypass: 91, pos: 87,
    knobs: [
      { p: 88, label: 'Key', min: 0, max: 11, def: 0, step: 1 },
      { p: 89, label: 'Scale', min: 0, max: 2, def: 0, step: 1 },
      { p: 90, label: 'Speed', min: 0, max: 1, def: 0.5 } ] },
  { id: 'harmonizer', title: 'Harmonizer', color: '#7ae0ff', on: 114, bypass: 118, pos: 115,
    knobs: [
      { p: 116, label: 'Interval', min: -12, max: 12, def: 7, step: 1, unit: 'st' },
      { p: 117, label: 'Mix', min: 0, max: 1, def: 0.4 } ] },
  { id: 'doubler', title: 'Doubler', color: '#a0c04f', on: 108, bypass: 113, pos: 109,
    knobs: [
      { p: 110, label: 'Delay', min: 5, max: 50, def: 20, unit: 'ms' },
      { p: 111, label: 'Depth', min: 0, max: 15, def: 4, unit: 'ms' },
      { p: 112, label: 'Mix', min: 0, max: 1, def: 0.4 } ] },
  { id: 'chorus', title: 'Chorus', color: '#4f8ef7', on: 27, bypass: 55, pos: 28,
    knobs: [
      { p: 29, label: 'Rate', min: 0.05, max: 5, def: 1, unit: 'Hz', log: true },
      { p: 30, label: 'Depth', min: 0.5, max: 20, def: 5, unit: 'ms' },
      { p: 31, label: 'Mix', min: 0, max: 1, def: 0.5 } ] },
  { id: 'phaser', title: 'Phaser', color: '#8f4ff7', on: 32, bypass: 56, pos: 33,
    knobs: [
      { p: 34, label: 'Rate', min: 0.05, max: 5, def: 0.5, unit: 'Hz', log: true },
      { p: 35, label: 'Depth', min: 0, max: 1, def: 0.7 },
      { p: 36, label: 'Mix', min: 0, max: 1, def: 0.5 } ] },
  { id: 'tremolo', title: 'Tremolo', color: '#4ff7e8', on: 37, bypass: 57, pos: 38,
    knobs: [
      { p: 39, label: 'Rate', min: 0.5, max: 15, def: 5, unit: 'Hz', log: true },
      { p: 40, label: 'Depth', min: 0, max: 1, def: 0.5 } ] },
  { id: 'exciter', title: 'Exciter', color: '#f7d24f', on: 119, bypass: 123, pos: 120,
    knobs: [
      { p: 121, label: 'Frequency', min: 1500, max: 14000, def: 6000, unit: 'Hz', log: true },
      { p: 122, label: 'Amount', min: 0, max: 1, def: 0.3 } ] },
  { id: 'delay', title: 'Delay', color: '#5ac0f7', on: 41, bypass: 58, pos: 42,
    knobs: [
      { p: 43, label: 'Time', min: 10, max: 1500, def: 300, unit: 'ms', log: true },
      { p: 44, label: 'Feedback', min: 0, max: 0.95, def: 0.3 },
      { p: 45, label: 'Mix', min: 0, max: 1, def: 0.3 } ] },
  { id: 'reverb', title: 'Reverb', color: '#6f7fe0', on: 46, bypass: 59, pos: 47,
    knobs: [
      { p: 48, label: 'Room Size', min: 0, max: 1, def: 0.5 },
      { p: 49, label: 'Damping', min: 0, max: 1, def: 0.5 },
      { p: 50, label: 'Mix', min: 0, max: 1, def: 0.3 } ] },
];
const pedById = Object.fromEntries(PEDALS.map(p => [p.id, p]));

function shortLabel(title) {
  const t = (title || '').trim(); if (!t) return '?';
  const w = t.split(/[\s\-_/]+/).filter(Boolean);
  if (w.length > 1) return w.map(x => x[0]).join('').toUpperCase().slice(0, 4);
  return t.length <= 4 ? t.toUpperCase() : t.slice(0, 4).toUpperCase();
}
function initials(title) {
  const w = (title || '').trim().split(/[\s\-_/]+/).filter(Boolean);
  if (w.length > 1) return w.map(x => x[0]).join('').toUpperCase();
  return w.length ? w[0].slice(0, 2).toUpperCase() : '?';
}

export function renderAmpForge({ params, setParam, onBypass, bypass, kind, ch, slotIdx, host }) {
  // Параметры CLAP AmpForge: id == номер параметра из схемы (gate_on=0…).
  // Индексируем по id (а не по позиции массива), т.к. у CLAP index≠id.
  const byId = {};
  for (const p of params) byId[p.id] = p;
  const val = (i, def) => { const p = byId[i]; return p && Number.isFinite(p.value) ? p.value : def; };
  const prm = (i) => byId[i] || {};
  // setParam для CLAP принимает index (позицию), конвертируем id→index.
  const indexOfId = (i) => { const p = byId[i]; return p && Number.isFinite(p.index) ? p.index : i; };
  const setP = (i, v) => { setParam(indexOfId(i), v); if (byId[i]) byId[i].value = v; };
  const isOn = (ped) => val(ped.on, 0) >= 0.5;
  const isBypassed = (ped) => val(ped.bypass, 0) >= 0.5;

  let selectedId = null;

  /* ---------- каркас ---------- */
  const card = el('div', 'slot-card native ampforge-card' + (bypass ? ' bypassed' : ''));
  const head = el('div', 'slot-head');
  head.append(el('span', 'slot-name', 'AmpForge'), el('span', 'slot-tag', 'CLAP'));
  const presetBar = el('div', 'af-presetbar');
  head.append(presetBar);
  const bypassBtn = el('button', 'slot-bypass' + (bypass ? ' on' : ''), 'BYPASS');
  bypassBtn.addEventListener('click', () => onBypass?.(!card.classList.contains('bypassed')));
  head.append(bypassBtn);
  card.append(head);

  const app = el('div', 'af-app');
  const palette = el('aside', 'af-palette');
  const rightCol = el('div', 'af-right');
  const board = el('section', 'af-board');
  const editor = el('div', 'af-editor');
  rightCol.append(board, editor);
  app.append(palette, rightCol);
  card.append(app);

  /* ---------- утилиты (Input + Tuner) ---------- */
  const utilWrap = el('div', 'af-utils');
  palette.append(utilWrap);
  // Input: gain knob + уровень входа (meter 1).
  const inputItem = el('div', 'af-util-inp');
  const gainKnob = makeKnob({
    min: -24, max: 24, value: val(72, 0), label: 'Gain', unit: 'dB', size: KNOB_SIZE,
    onChange: (v) => setP(72, v),
  });
  const inMeterCv = el('canvas', 'af-inmeter');
  const inLabel = el('div', 'af-inlabel', 'Input');
  inputItem.append(inLabel, inMeterCv, gainKnob);
  utilWrap.append(inputItem);
  // Tuner: частота (meter 3) + нота.
  const tunerItem = el('div', 'af-util-tun');
  const tunerCv = el('canvas', 'af-tunercv');
  const tunerNote = el('div', 'af-tunnote', '—');
  const tunerOn = el('button', 'af-onbtn', 'OFF');
  tunerOn.title = 'Тюнер вкл/выкл';
  tunerOn.addEventListener('click', () => {
    const nv = val(76, 0) >= 0.5 ? 0 : 1; setP(76, nv);
    tunerOn.textContent = nv ? 'ON' : 'OFF'; tunerOn.classList.toggle('on', !!nv);
  });
  tunerOn.textContent = val(76, 0) >= 0.5 ? 'ON' : 'OFF';
  tunerOn.classList.toggle('on', val(76, 0) >= 0.5);
  const tunerHead = el('div', 'af-tuntop');
  tunerHead.append(el('span', 'af-inlabel', 'Tuner'), tunerOn);
  tunerItem.append(tunerHead, tunerCv, tunerNote);
  utilWrap.append(tunerItem);

  /* ---------- палитра педалей ---------- */
  const pTitle = el('h3', null, 'Педали');
  palette.append(pTitle);
  const pals = {};
  function buildPalette() {
    for (const ped of PEDALS) {
      const it = el('div', 'af-pitem');
      const sw = el('span', 'af-sw'); sw.style.background = ped.color;
      const btn = el('button', 'af-onbtn', '');
      btn.title = 'Вкл/выкл педаль (добавить/убрать с доски)';
      btn.addEventListener('click', (e) => { e.stopPropagation(); togglePedal(ped.id); });
      it.append(sw, el('span', 'af-pname', ped.title), btn);
      it.addEventListener('click', () => { selectedId = ped.id; renderEditor(); refreshBoard(); });
      palette.append(it);
      pals[ped.id] = { item: it, btn };
    }
  }

  /* ---------- педалборд ---------- */
  const onBoard = () => PEDALS.filter(p => isOn(p))
    .slice().sort((a, b) => val(a.pos, 0) - val(b.pos, 0));

  function makeChip(ped) {
    const chip = el('div', 'af-chip' + (selectedId === ped.id ? ' sel' : '') + (isBypassed(ped) ? ' bypassed' : ''));
    chip.dataset.id = ped.id;
    chip.style.backgroundColor = ped.color;
    const nm = el('div', 'af-chip-nm');
    const t = el('span', 'af-chip-t', shortLabel(ped.title));
    nm.append(t, el('span', 'af-chip-pos', ''));
    chip.append(nm, el('span', 'af-chip-led'));
    chip.title = ped.title;
    requestAnimationFrame(() => {
      if (t.scrollWidth > t.clientWidth + 1 && !t.classList.contains('compact')) {
        t.textContent = initials(ped.title); t.classList.add('compact');
      }
    });
    return chip;
  }

  function refreshBoard() {
    board.innerHTML = '';
    const on = onBoard();
    if (!on.length) board.append(el('div', 'af-emptyhint', 'Нет включённых педалей. Включите слева (ON).'));
    else on.forEach(p => board.append(makeChip(p)));
    board.querySelectorAll('.af-chip').forEach((c, i) => {
      const pos = c.querySelector('.af-chip-pos'); if (pos) pos.textContent = String(i);
    });
    for (const ped of PEDALS) {
      const on2 = isOn(ped);
      const pal = pals[ped.id];
      pal.item.classList.toggle('on', on2);
      pal.item.classList.toggle('offboard', !on2);
      pal.btn.textContent = on2 ? 'ON' : 'OFF';
      pal.btn.classList.toggle('on', on2);
    }
  }

  // Пересчёт position-параметров по порядку ON-педалей: 0,1,2,…
  function applyPositions() {
    const on = onBoard();
    on.forEach((ped, i) => {
      if (Math.round(val(ped.pos, 0)) !== i) setP(ped.pos, i);
    });
  }

  function turnOn(id) {
    const ped = pedById[id]; if (!ped) return;
    const others = PEDALS.filter(p => p.id !== id && isOn(p));
    let next = 0; for (const o of others) next = Math.max(next, Math.round(val(o.pos, 0)) + 1);
    setP(ped.on, 1); setP(ped.pos, next);
    applyPositions(); refreshBoard(); if (selectedId === id) renderEditor();
  }
  function turnOff(id) {
    const ped = pedById[id]; if (!ped) return;
    setP(ped.on, 0); applyPositions();
    refreshBoard(); if (selectedId === id) renderEditor();
  }
  function togglePedal(id) { isOn(pedById[id]) ? turnOff(id) : turnOn(id); }

  // Перестановка: вставить moved перед/после target (по позиции указателя).
  function reorder(movedId, targetId, before) {
    const order = onBoard().map(p => p.id);
    const from = order.indexOf(movedId); if (from < 0) return;
    order.splice(from, 1);
    let at = order.indexOf(targetId); if (at < 0) at = order.length;
    if (!before) at += 1;
    order.splice(at, 0, movedId);
    // Записываем новые позиции по порядку.
    order.forEach((id, i) => { const ped = pedById[id]; if (ped) setP(ped.pos, i); });
    refreshBoard();
  }

  /* ---------- редактор ---------- */
  function renderEditor() {
    editor.innerHTML = '';
    if (!selectedId || !pedById[selectedId]) {
      editor.append(el('div', 'af-emptyhint', 'Нажмите на педаль на доске (или в списке), чтобы её отредактировать.'));
      return;
    }
    const ped = pedById[selectedId];
    const on = isOn(ped);
    const eh = el('div', 'af-ehead');
    const badge = el('span', 'af-badge', ped.title); badge.style.background = ped.color;
    eh.append(badge);
    // Bypass-тумблер.
    const bp = isBypassed(ped);
    const bpTog = el('label', 'af-toggle' + (bp ? ' on' : ''));
    bpTog.append(el('span', 'af-toggle-led'), el('span', 'af-toggle-cap', 'Bypass'));
    bpTog.addEventListener('click', (e) => {
      e.preventDefault(); setP(ped.bypass, bp ? 0 : 1); renderEditor(); refreshBoard();
    });
    eh.append(bpTog);
    // On/Off.
    const onTog = el('label', 'af-toggle' + (on ? ' on' : ''));
    onTog.append(el('span', 'af-toggle-led'), el('span', 'af-toggle-cap', on ? 'On' : 'Off'));
    onTog.addEventListener('click', (e) => { e.preventDefault(); togglePedal(ped.id); });
    eh.append(onTog);
    editor.append(eh);

    const wrap = el('div', 'af-eknobs' + (on ? '' : ' off'));
    for (const kn of ped.knobs) {
      const p = prm(kn.p);
      const k = makeKnob({
        min: p.min ?? kn.min, max: p.max ?? kn.max,
        value: val(kn.p, kn.def), label: kn.label, unit: p.unit ?? kn.unit ?? '',
        log: kn.log || !!(p.log && p.min > 0), size: KNOB_SIZE,
        onChange: (v) => setP(kn.p, v),
      });
      if (kn.step) k.setStep?.(kn.step);
      wrap.append(k);
    }
    editor.append(wrap);
  }

  /* ---------- drag&drop по доске (pointer) ---------- */
  let drag = null; const DRAG_THRESHOLD = 4; let marker = null;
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
    const r = gap.r, w = 16, x = gap.before ? r.left - 5 : r.right + 5;
    m.style.display = 'flex';
    m.style.left = (x - w / 2) + 'px';
    m.style.top = (r.top - 16) + 'px';
    m.style.height = (r.height + 28) + 'px';
  }

  // Найти чип под кликом и сторону (before/after) по половине чипа.
  function gapAt(cx, cy, exclude) {
    let gap = null;
    for (const o of board.querySelectorAll('.af-chip')) {
      if (o === exclude) continue;
      const r = o.getBoundingClientRect();
      const dy = Math.max(0, r.top - cy, cy - (r.top + r.height));
      const before = cx <= (r.left + r.width / 2);
      // score: ищем чип, в чью горизонтальную полосу попал указатель.
      const dx = cx < r.left ? r.left - cx : (cx > r.right ? cx - r.right : 0);
      const score = dx + dy * 2;
      if (!gap || score < gap.score) gap = { o, r, before, score };
    }
    return gap;
  }

  board.addEventListener('pointerdown', (e) => {
    const chip = e.target.closest && e.target.closest('.af-chip');
    if (!chip) return;
    drag = { id: chip.dataset.id, chip, active: false, pid: e.pointerId,
             x0: e.clientX, y0: e.clientY, moves: 0, target: null, before: null };
    try { chip.setPointerCapture?.(e.pointerId); } catch { /* ignore */ }
  });

  board.addEventListener('pointermove', (e) => {
    const d = drag; if (!d || e.pointerId !== d.pid) return;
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
    const gap = gapAt(e.clientX, e.clientY, d.chip);
    d.target = gap ? gap.o.dataset.id : null;
    d.before = gap ? gap.before : null;
    updateMarker(gap);
  });

  function endDrag(e) {
    const d = drag; if (!d || (e && e.pointerId !== d.pid)) return;
    drag = null; hideMarker();
    const cancelled = e && e.type === 'pointercancel';
    for (const p of ['position','left','top','width','height','margin','transform','zIndex'])
      d.chip.style[p] = '';
    d.chip.classList.remove('dragging');
    if (!cancelled && d.active && d.target && d.target !== d.id) {
      reorder(d.id, d.target, d.before);
    } else if (!cancelled && d.moves < 3) {
      selectedId = d.id; renderEditor(); refreshBoard();
    }
  }
  board.addEventListener('pointerup', endDrag);
  board.addEventListener('pointercancel', endDrag);

  /* ---------- пресеты (локально: сохранить/загрузить/экспорт/импорт) ---------- */
  const PRESET_KEY = (k, c, s) => `mixg.ampforge.preset.${k}:${c}:${s}`;
  const snapshot = () => {
    const o = {};
    for (const ped of PEDALS) {
      o[ped.id] = { on: val(ped.on, 0), bypass: val(ped.bypass, 0), pos: val(ped.pos, 0), knobs: {} };
      for (const kn of ped.knobs) o[ped.id].knobs[kn.p] = val(kn.p, kn.def);
    }
    o.inputGain = val(72, 0);
    return o;
  };
  const applySnapshot = (snap) => {
    if (!snap) return;
    if (Number.isFinite(snap.inputGain)) setP(72, snap.inputGain);
    for (const ped of PEDALS) {
      const s = snap[ped.id]; if (!s) continue;
      setP(ped.on, s.on ? 1 : 0); setP(ped.bypass, s.bypass ? 1 : 0); setP(ped.pos, s.pos);
      for (const kn of ped.knobs) if (Number.isFinite(s.knobs?.[kn.p])) setP(kn.p, s.knobs[kn.p]);
    }
    refreshBoard(); renderEditor(); refreshUtils();
  };
  const savePreset = () => {
    const name = prompt('Имя пресета:', 'Preset');
    if (!name) return;
    localStorage.setItem(PRESET_KEY(kind, ch, slotIdx) + ':' + name, JSON.stringify(snapshot()));
    flash('Сохранено «' + name + '»');
  };
  const loadPreset = () => {
    const names = listPresets();
    if (!names.length) { flash('Нет сохранённых пресетов'); return; }
    const name = prompt('Загрузить пресет:\n' + names.join(', '), names[0]);
    if (!name) return;
    const raw = localStorage.getItem(PRESET_KEY(kind, ch, slotIdx) + ':' + name);
    if (!raw) { flash('Не найден'); return; }
    try { applySnapshot(JSON.parse(raw)); flash('Загружено «' + name + '»'); } catch { flash('Ошибка'); }
  };
  const listPresets = () => {
    const pre = PRESET_KEY(kind, ch, slotIdx) + ':';
    const out = [];
    for (let i = 0; i < localStorage.length; ++i) {
      const k2 = localStorage.key(i);
      if (k2 && k2.startsWith(pre)) out.push(k2.slice(pre.length));
    }
    return out;
  };
  const exportPreset = () => {
    const data = JSON.stringify(snapshot(), null, 2);
    const blob = new Blob([data], { type: 'application/json' });
    const a = el('a'); a.href = URL.createObjectURL(blob); a.download = 'ampforge.json';
    a.click(); URL.revokeObjectURL(a.href); flash('Экспорт');
  };
  const importPreset = () => {
    const inp = el('input'); inp.type = 'file'; inp.accept = '.json,application/json';
    inp.onchange = () => {
      const f = inp.files && inp.files[0]; if (!f) return;
      const rd = new FileReader();
      rd.onload = () => { try { applySnapshot(JSON.parse(rd.result)); flash('Импорт'); } catch { flash('Ошибка файла'); } };
      rd.readAsText(f);
    };
    inp.click();
  };
  const mkBtn = (label, fn) => { const b = el('button', 'af-pbtn', label); b.addEventListener('click', fn); return b; };

  // Загрузка IR (.wav) / NAM (.nam) — грузим байты на сервер, затем пишем
  // серверный путь в state-ключ CLAP-плагина (cabinet_ir_path / nam_model_path).
  // После записи читаем ключ обратно: плагин применяет путь только если файл
  // реально загрузился (loadImpulseResponse/loadModel). Пусто → файл отклонён.
  const stateStatus = el('div', 'af-statline');
  const showState = async () => {
    try {
      const r = (k) => fetch(`/api/slot/state?kind=${encodeURIComponent(kind)}&ch=${ch}&slot=${slotIdx}&key=${k}`, { cache: 'no-store' }).then(x => x.json());
      const [ir, nam] = await Promise.all([r('cabinet_ir_path'), r('nam_model_path')]);
      const bn = (p) => p ? p.split('/').pop() : '';
      stateStatus.textContent = 'IR: ' + (bn(ir.value) || '—') + '   ·   NAM: ' + (bn(nam.value) || '—');
    } catch { /* ignore */ }
  };
  const uploadStateFile = (accept, ext, stateKey) => {
    const inp = el('input'); inp.type = 'file'; inp.accept = accept;
    inp.onchange = async () => {
      const f = inp.files && inp.files[0]; if (!f) return;
      flash('Загрузка ' + ext + '…');
      try {
        const up = await fetch(`/api/slot/state/upload?ext=${encodeURIComponent(ext)}&name=${encodeURIComponent(f.name)}`,
                               { method: 'POST', body: f }).then(x => x.json());
        if (!up.ok) { flash('Загрузка не удалась'); return; }
        const s = await fetch('/api/slot/state', {
          method: 'POST', headers: { 'Content-Type': 'application/json' },
          body: JSON.stringify({ kind, ch, slot: slotIdx, key: stateKey, value: up.path }),
        }).then(x => x.json());
        if (!s.ok) { flash('Слот не принял файл'); return; }
        // Проверяем, что плагин реально применил путь (иначе — невалидный файл).
        const rb = await fetch(`/api/slot/state?kind=${encodeURIComponent(kind)}&ch=${ch}&slot=${slotIdx}&key=${stateKey}`, { cache: 'no-store' }).then(x => x.json());
        if (rb && rb.value) { flash(ext.toUpperCase() + ' загружен: ' + f.name); }
        else { flash('Файл отклонён (неверный формат ' + ext + ')'); }
        showState();
      } catch { flash('Ошибка загрузки'); }
    };
    inp.click();
  };
  // Сброс модели/импульса (пустое значение принимает setState как «выгрузить»
  // только для cabinet; для NAM пустая строка — no-op, поэтому шлём пусто).
  const clearState = (stateKey, label) => async () => {
    try {
      await fetch('/api/slot/state', { method: 'POST', headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ kind, ch, slot: slotIdx, key: stateKey, value: '' }) });
      flash(label + ' сброшен'); showState();
    } catch { flash('Ошибка'); }
  };

  presetBar.append(
    mkBtn('Save', savePreset), mkBtn('Load', loadPreset),
    mkBtn('Export', exportPreset), mkBtn('Import', importPreset),
    mkBtn('IR…', () => uploadStateFile('.wav,audio/wav', '.wav', 'cabinet_ir_path')),
    mkBtn('NAM…', () => uploadStateFile('.nam', '.nam', 'nam_model_path')),
    mkBtn('IR✕', clearState('cabinet_ir_path', 'IR')),
    mkBtn('NAM✕', clearState('nam_model_path', 'NAM'))
  );
  head.appendChild(stateStatus);
  showState();

  /* ---------- индикатор входа + тюнер (метры) ---------- */
  let visIn = 0, tunerHz = 0;
  function refreshUtils() {
    // перерисовать scale на индикаторе входа (значение не меняется)
  }
  function drawInput() {
    const { w, h, ctx } = canvasDpr(inMeterCv);
    ctx.clearRect(0, 0, w, h);
    ctx.fillStyle = '#0a0a0f'; ctx.fillRect(0, 0, w, h);
    const frac = Math.max(0, Math.min(1, visIn));
    const bh = (h - 4) * frac;
    const grd = ctx.createLinearGradient(0, h, 0, 0);
    grd.addColorStop(0, '#3ddc84'); grd.addColorStop(0.7, '#ffd54f'); grd.addColorStop(1, '#ff5252');
    ctx.fillStyle = grd; ctx.fillRect(2, h - 2 - bh, w - 4, bh);
    ctx.strokeStyle = '#2a2a36'; ctx.strokeRect(1.5, 1.5, w - 3, h - 3);
  }
  function drawTuner() {
    const { w, h, ctx } = canvasDpr(tunerCv);
    ctx.clearRect(0, 0, w, h);
    ctx.strokeStyle = '#2c3346'; ctx.lineWidth = 2;
    ctx.beginPath(); ctx.moveTo(8, h - 4); ctx.lineTo(w - 8, h - 4); ctx.stroke();
    if (tunerHz > 20) {
      const names = ['C','C#','D','D#','E','F','F#','G','G#','A','A#','B'];
      const midi = Math.round(69 + 12 * Math.log2(tunerHz / 440));
      const cents = Math.round(1200 * Math.log2(tunerHz / (440 * Math.pow(2, (midi - 69) / 12))));
      const note = names[((midi % 12) + 12) % 12] + (Math.floor(midi / 12) - 1);
      tunerNote.textContent = note + ' ' + (cents >= 0 ? '+' : '') + cents + '¢';
      const cm = Math.max(-50, Math.min(50, cents));
      const x = w / 2 + (w / 2 - 10) * cm / 50;
      ctx.fillStyle = Math.abs(cm) < 5 ? '#3ddc84' : '#ffd54f';
      ctx.beginPath(); ctx.moveTo(x, h - 10); ctx.lineTo(x - 4, h - 1); ctx.lineTo(x + 4, h - 1); ctx.closePath(); ctx.fill();
    } else {
      tunerNote.textContent = '—';
    }
  }

  // CLAP-плагин отдаёт input_level (id 124) и tuner (id 126)
  // как output-ПАРАМЕТРЫ (не метры) — опрашиваем /api/slot/outputs.
  let meterTimer = 0;
  const pollOutputs = async () => {
    try {
      const r = await fetch(`/api/slot/outputs?kind=${encodeURIComponent(kind)}&ch=${ch}&slot=${slotIdx}`, { cache: 'no-store' });
      const j = await r.json();
      const o = j.outputs || {};
      const inLvl = Number(o['124'] ?? 0);
      visIn += (inLvl - visIn) * 0.5;
      tunerHz = Number(o['126'] ?? 0);
      drawInput(); drawTuner();
    } catch { /* ignore */ }
  };
  meterTimer = setInterval(pollOutputs, 66);
  pollOutputs();

  // Остановка опроса при удалении карточки.
  const stopMeters = () => { if (meterTimer) { clearInterval(meterTimer); meterTimer = 0; } };

  /* ---------- первый рендер ---------- */
  buildPalette();
  refreshBoard();
  renderEditor();
  drawInput(); drawTuner();

  function flash(msg) {
    const t = el('span', 'af-flash', msg);
    head.append(t); setTimeout(() => t.remove(), 2200);
  }

  const origRemove = card.remove.bind(card);
  card.remove = () => {
    stopMeters && stopMeters();
    if (marker && marker.parentNode) marker.parentNode.removeChild(marker);
    origRemove();
  };
  return card;
}
