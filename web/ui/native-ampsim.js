/* ==========================================================================
   MIX.G — UI нативного симулятора усилителя (ядро "ampsim").
   Порт Amp (AmpBlock) из Bass.G: Drive + тон-стек Bass/Mid/Treble/Presence +
   Volume, выбор голоса (гитарные/басовые пресеты) и типа лампы (tanh / 12AX7 /
   6L6 / EL34 / 6V6), Dry/Wet.

   Оформление — как у компрессора/гейта:
     верх (lspcomp-top): IN meter → выборы/Amp/Valve → OUT meter;
     низ  (lspcomp-lower): секции (Amp / Tone / Levels / Dry/Wet) с кнобами.

   Параметры (ampsimparam): 0 type, 1 drive, 2 bass, 3 mid, 4 treble,
   5 presence, 6 volume, 7 valve, 8 dry (dB), 9 wet (dB).
   Метры: 0 in, 1 out (дБ).
   ========================================================================== */

import { el, makeKnob, KNOB_SIZE } from './native-controls.js';
import { mountInOutMeters } from './native-meter.js';

const P = { TYPE: 0, DRIVE: 1, BASS: 2, MID: 3, TREBLE: 4, PRESENCE: 5, VOLUME: 6, VALVE: 7, DRY: 8, WET: 9 };

const VOICES = ['Modern', 'Vintage', 'Crunch', 'Hi-Gain',
                'Bass Clean', 'Bass Vintage', 'Bass Tube', 'Bass Fuzz'];
const VALVES = ['Tanh', '12AX7', '6L6', 'EL34', '6V6'];

export function renderAmpSim({ params, setParam, onBypass, bypass, kind, ch, slotIdx }) {
  const v = (i) => { const p = params[i]; return p && Number.isFinite(p.value) ? p.value : (p?.def ?? 0); };
  const prm = (i) => params[i] || { min: 0, max: 1, def: 0, value: 0 };
  const setP = (i, x) => { setParam(i, x); if (params[i]) params[i].value = x; };

  const card = el('div', 'slot-card native ampsim-card comp-card' + (bypass ? ' bypassed' : ''));
  card.style.setProperty('--fc', '#e0743f');

  /* ---------- шапка ---------- */
  const head = el('div', 'slot-head');
  head.append(el('span', 'slot-name', 'AMP SIM'), el('span', 'slot-tag', 'native'));
  const bypassBtn = el('button', 'slot-bypass' + (bypass ? ' on' : ''), 'BYPASS');
  bypassBtn.addEventListener('click', () => onBypass?.(!card.classList.contains('bypassed')));
  head.append(bypassBtn);
  card.append(head);

  /* ---------- верхняя зона: IN meter + выборы + OUT meter ---------- */
  const top = el('div', 'lspcomp-top ampsim-top');
  const meters = mountInOutMeters({ kind, ch, slotIdx, card, bare: true });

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
  top.append(meters.in.box, selRow, meters.out.box);
  card.append(top);

  /* ---------- нижняя зона: секции с кнобами ---------- */
  const lower = el('div', 'lspcomp-lower');
  const mkSect = (title) => {
    const s = el('div', 'lspcomp-sect');
    s.append(el('div', 'lspcomp-scap', title));
    const body = el('div', 'lspcomp-sbody');
    s.append(body);
    return { s, body };
  };
  const addKnob = (body, id, label, unit) => {
    const p = prm(id);
    const kn = makeKnob({
      min: p.min, max: p.max, value: v(id), label, unit: unit || '', log: !!p.log,
      size: KNOB_SIZE, hint: p.desc || '',
      onChange: (x) => setP(id, x),
    });
    body.append(kn);
    return kn;
  };

  const secAmp = mkSect('Amp');
  addKnob(secAmp.body, P.DRIVE, 'Drive', 'dB');
  addKnob(secAmp.body, P.VOLUME, 'Volume', 'dB');

  const secTone = mkSect('Tone');
  addKnob(secTone.body, P.BASS, 'Bass', 'dB');
  addKnob(secTone.body, P.MID, 'Mid', 'dB');
  addKnob(secTone.body, P.TREBLE, 'Treble', 'dB');
  addKnob(secTone.body, P.PRESENCE, 'Presence', 'dB');

  // Dry/Wet: out = in·dryLin + processed·wetLin (как в компрессоре).
  const secMix = mkSect('Dry/Wet');
  addKnob(secMix.body, P.DRY, 'Dry', 'dB');
  addKnob(secMix.body, P.WET, 'Wet', 'dB');

  lower.append(secAmp.s, secTone.s, secMix.s);
  card.append(lower);

  const origRemove = card.remove.bind(card);
  card.remove = () => { meters.stop(); origRemove(); };
  return card;
}
