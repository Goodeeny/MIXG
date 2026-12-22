/* ==========================================================================
   MIX.G — UI нативного симулятора усилителя (ядро "ampsim").
   Порт Amp (AmpBlock) из Bass.G: Drive + тон-стек Bass/Mid/Treble/Presence +
   Volume, выбор голоса (гитарные/басовые пресеты) и типа лампы (tanh / 12AX7 /
   6L6 / EL34 / 6V6).

   Параметры (ampsimparam): 0 type, 1 drive, 2 bass, 3 mid, 4 treble,
   5 presence, 6 volume, 7 valve.
   ========================================================================== */

import { el, makeKnob, KNOB_SIZE } from './native-controls.js';

const P = { TYPE: 0, DRIVE: 1, BASS: 2, MID: 3, TREBLE: 4, PRESENCE: 5, VOLUME: 6, VALVE: 7 };

const VOICES = ['Modern', 'Vintage', 'Crunch', 'Hi-Gain',
                'Bass Clean', 'Bass Vintage', 'Bass Tube', 'Bass Fuzz'];
const VALVES = ['Tanh', '12AX7', '6L6', 'EL34', '6V6'];

export function renderAmpSim({ params, setParam, onBypass, bypass }) {
  const v = (i) => { const p = params[i]; return p && Number.isFinite(p.value) ? p.value : (p?.def ?? 0); };
  const prm = (i) => params[i] || { min: 0, max: 1, def: 0, value: 0 };
  const setP = (i, x) => { setParam(i, x); if (params[i]) params[i].value = x; };

  const card = el('div', 'slot-card native ampsim-card' + (bypass ? ' bypassed' : ''));
  card.style.setProperty('--fc', '#e0743f');

  const head = el('div', 'slot-head');
  head.append(el('span', 'slot-name', 'AMP SIM'), el('span', 'slot-tag', 'native'));
  const bypassBtn = el('button', 'slot-bypass' + (bypass ? ' on' : ''), 'BYPASS');
  bypassBtn.addEventListener('click', () => onBypass?.(!card.classList.contains('bypassed')));
  head.append(bypassBtn);
  card.append(head);

  // --- Выборы: Voice (amp type) и Valve (модель насыщения) ---
  const selRow = el('div', 'ampsim-selects');
  const mkField = (label, cls, options, cur, onChange) => {
    const f = el('label', 'ampsim-field');
    f.append(el('span', 'ampsim-lbl', label));
    const s = el('select', 'comp-sc-select ' + cls);
    options.forEach((name, i) => {
      const o = el('option', null, name); o.value = String(i);
      if (i === cur) o.selected = true;
      s.appendChild(o);
    });
    s.addEventListener('change', () => onChange(Number(s.value)));
    f.append(s);
    return f;
  };
  selRow.append(
    mkField('Amp', 'ampsim-voice', VOICES, Math.round(v(P.TYPE)), (x) => setP(P.TYPE, x)),
    mkField('Valve', 'ampsim-valve', VALVES, Math.round(v(P.VALVE)), (x) => setP(P.VALVE, x)),
  );
  card.append(selRow);

  // --- Тон-стек и уровни ---
  const body = el('div', 'ampsim-knobs');
  const addKnob = (id, label, unit) => {
    const p = prm(id);
    const kn = makeKnob({
      min: p.min, max: p.max, value: v(id), label, unit, size: KNOB_SIZE,
      hint: p.desc || '',
      onChange: (x) => setP(id, x),
    });
    body.append(kn);
    return kn;
  };
  addKnob(P.DRIVE, 'Drive', 'dB');
  addKnob(P.BASS, 'Bass', 'dB');
  addKnob(P.MID, 'Mid', 'dB');
  addKnob(P.TREBLE, 'Treble', 'dB');
  addKnob(P.PRESENCE, 'Presence', 'dB');
  addKnob(P.VOLUME, 'Volume', 'dB');
  card.append(body);

  return card;
}
