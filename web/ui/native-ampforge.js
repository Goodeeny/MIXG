/* ==========================================================================
   MIX.G — UI нативного AmpForge (гитарная цепочка).

   Повторяет вид headless-плагина AmpForge (tools/clap-web-demo/web):
     * цветные «педальные» карточки секций с цветом из ui_schema AmpForge;
     * каждая карточка — бейдж-title в цвете педали, переключатель On/Off и
       ручки (knob) секции;
     * карточки стоят в ряд (педалборд) внутри div слота.

   Отличие от headless: там плагин отдаёт ui_schema.json и шлёт /set по
   глобальным param-id. Здесь модель — нативное ядро mixg::dsp::ampforge,
   поэтому карточки описывают ровно ТЕ секции, что реализованы в ядре
   (input/gate/comp/distortion/amp/chorus/delay/reverb), а значения идут
   через универсальный протокол слота: setParam(index, value).

   Индексы параметров совпадают с src/dsp/AmpForge.h (ampparam::k…).
   ========================================================================== */

import { el, makeKnob, startSlotMeters } from './native-controls.js';

/* Цвета и заголовки совпадают с ui_schema AmpForge (visual parity). */
const SECTIONS = [
  {
    id: 'input', title: 'Input', color: '#96a5b9', onParam: null,
    knobs: [
      { p: 0, label: 'Gain', min: -24, max: 24, def: 0, unit: 'dB' },
    ],
  },
  {
    id: 'gate', title: 'Gate', color: '#f7b14f', onParam: 1,
    knobs: [
      { p: 2, label: 'Threshold', min: -80, max: 0, def: -50, unit: 'dB' },
      { p: 4, label: 'Attack',    min: 0.5, max: 50, def: 5, unit: 'ms', log: true },
      { p: 5, label: 'Release',   min: 10, max: 1000, def: 150, unit: 'ms', log: true },
      { p: 3, label: 'Range',     min: 0, max: 80, def: 40, unit: 'dB' },
    ],
  },
  {
    id: 'comp', title: 'Compressor', color: '#4fd0f7', onParam: 6,
    knobs: [
      { p: 7,  label: 'Threshold', min: -60, max: 0, def: -18, unit: 'dB' },
      { p: 8,  label: 'Ratio',     min: 1, max: 20, def: 4, unit: ':1' },
      { p: 9,  label: 'Attack',    min: 0.5, max: 100, def: 10, unit: 'ms', log: true },
      { p: 10, label: 'Release',   min: 10, max: 1000, def: 100, unit: 'ms', log: true },
      { p: 11, label: 'Makeup',    min: 0, max: 24, def: 0, unit: 'dB' },
    ],
  },
  {
    id: 'distortion', title: 'Distortion', color: '#f7824f', onParam: 12,
    knobs: [
      { p: 13, label: 'Drive', min: 1, max: 30, def: 4, unit: 'x' },
      { p: 14, label: 'Tone',  min: 0.05, max: 1, def: 0.5 },
      { p: 15, label: 'Level', min: -24, max: 12, def: 0, unit: 'dB' },
    ],
  },
  {
    id: 'amp', title: 'Amp', color: '#f74f4f', onParam: 16,
    knobs: [
      { p: 17, label: 'Drive',  min: 0, max: 36, def: 0, unit: 'dB' },
      { p: 18, label: 'Bass',   min: -12, max: 12, def: 0, unit: 'dB' },
      { p: 19, label: 'Mid',    min: -12, max: 12, def: 0, unit: 'dB' },
      { p: 20, label: 'Treble', min: -12, max: 12, def: 0, unit: 'dB' },
      { p: 21, label: 'Volume', min: -24, max: 12, def: 0, unit: 'dB' },
      { p: 22, label: 'Presence', min: 0, max: 12, def: 0, unit: 'dB' },
    ],
  },
  {
    id: 'chorus', title: 'Chorus', color: '#4f8ef7', onParam: 23,
    knobs: [
      { p: 24, label: 'Rate',  min: 0.05, max: 5, def: 1, unit: 'Hz', log: true },
      { p: 25, label: 'Depth', min: 0.5, max: 20, def: 5, unit: 'ms' },
      { p: 26, label: 'Mix',   min: 0, max: 1, def: 0.5 },
    ],
  },
  {
    id: 'delay', title: 'Delay', color: '#5ac0f7', onParam: 27,
    knobs: [
      { p: 28, label: 'Time',     min: 10, max: 1500, def: 300, unit: 'ms', log: true },
      { p: 29, label: 'Feedback', min: 0, max: 0.95, def: 0.3 },
      { p: 30, label: 'Mix',      min: 0, max: 1, def: 0.3 },
    ],
  },
  {
    id: 'reverb', title: 'Reverb', color: '#6f7fe0', onParam: 31,
    knobs: [
      { p: 32, label: 'Room Size', min: 0, max: 1, def: 0.5 },
      { p: 33, label: 'Damping',   min: 0, max: 1, def: 0.5 },
      { p: 34, label: 'Mix',       min: 0, max: 1, def: 0.3 },
    ],
  },
];

/* Тумблер On/Off в стиле headless AmpForge (.toggle): LED-ползунок + подпись. */
function makeToggle(onLabel, initial, onChange) {
  let on = initial >= 0.5;
  const t = el('label', 'af-toggle' + (on ? ' on' : ''));
  const led = el('span', 'af-toggle-led');
  const cap = el('span', 'af-toggle-cap', onLabel);
  t.append(led, cap);
  t.addEventListener('click', (e) => {
    e.preventDefault();
    on = !on;
    t.classList.toggle('on', on);
    onChange(on ? 1 : 0);
  });
  return {
    root: t,
    set(v) { on = v >= 0.5; t.classList.toggle('on', on); },
  };
}

export function renderAmpForge({ params, setParam, onBypass, bypass, kind, ch, slotIdx, host }) {
  const val = (i, def) => {
    const p = params[i];
    return p && Number.isFinite(p.value) ? p.value : def;
  };
  const prm = (i) => params[i] || {};

  // Корень карточки слота (общая рамка MIX.G, но тело — в стиле AmpForge).
  const card = el('div', 'slot-card native ampforge-card' + (bypass ? ' bypassed' : ''));
  const head = el('div', 'slot-head');
  head.append(el('span', 'slot-name', 'AmpForge'), el('span', 'slot-tag', 'нативный'));
  const grReadout = el('span', 'af-gr', 'GR 0.0 dB');
  head.append(grReadout);
  const bypassBtn = el('button', 'slot-bypass' + (bypass ? ' on' : ''), 'BYPASS');
  bypassBtn.addEventListener('click', () => onBypass?.(!bypass));
  head.append(bypassBtn);
  card.append(head);

  // Педалборд: горизонтальный ряд цветных карточек секций.
  const board = el('div', 'af-board');
  const knobSet = {};     // paramIdx -> knob control
  const toggleSet = {};   // paramIdx(on) -> toggle control

  for (const sec of SECTIONS) {
    const pedal = el('div', 'af-pedal');
    // Цветная шапка-бейдж в цвете педали (как .badge в headless).
    const badge = el('div', 'af-badge', sec.title);
    badge.style.background = sec.color;
    pedal.append(badge);

    // On/Off секции (если у секции есть onParam).
    let onNow = sec.onParam != null ? val(sec.onParam, 0) : 1;
    if (sec.onParam != null) {
      const tg = makeToggle('On', onNow, (v) => { setParam(sec.onParam, v); if (params[sec.onParam]) params[sec.onParam].value = v; applyDim(); });
      toggleSet[sec.onParam] = tg;
      pedal.append(tg.root);
    }

    const knobRow = el('div', 'af-knobs');
    for (const k of sec.knobs) {
      const p = prm(k.p);
      const kn = makeKnob({
        min: p.min ?? k.min, max: p.max ?? k.max,
        value: val(k.p, k.def),
        label: k.label, unit: p.unit ?? k.unit ?? '',
        // Лог-шкала: параметр ядра сам может не помечать log, но для частот/времён
        // в AmpForge берём log, как в headless (kind не влияет на отправку).
        log: k.log || !!(p.log && p.min > 0),
        size: 52,
        onChange: (v) => { setParam(k.p, v); if (params[k.p]) params[k.p].value = v; },
      });
      knobSet[k.p] = kn;
      knobRow.append(kn);
    }
    pedal.append(knobRow);
    board.append(pedal);
  }
  card.append(board);

  // Затемнение выключенной секции (как opacity/p-e-none в headless).
  function applyDim() {
    // dim per-pedal by its toggle
    const pedals = board.children;
    SECTIONS.forEach((sec, i) => {
      const off = sec.onParam != null && (val(sec.onParam, 0) < 0.5);
      pedals[i].classList.toggle('off', off);
    });
  }
  applyDim();

  // Живой GR компрессора из метра ядра (kMeterGr = 0).
  const stopMeters = startSlotMeters(kind, ch, slotIdx, host || card, (meters) => {
    const gr = meters?.[0] ?? 0;
    grReadout.textContent = `GR ${gr.toFixed(1)} dB`;
  });

  const origRemove = card.remove.bind(card);
  card.remove = () => { stopMeters && stopMeters(); origRemove(); };
  return card;
}
