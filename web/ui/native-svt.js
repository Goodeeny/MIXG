/* ==========================================================================
   MIX.G — UI нативного басового преампа Ampeg SVT (ядро "svtpreamp").
   Порт SvtPreampBlock из Bass.G: тональный стек Ampeg (Bass/Mid/Treble) +
   ламповый каскад 12AX7 + кабинетный срез.

   Параметры (svtparam): 0 bass, 1 mid, 2 treble, 3 mid_freq (для совместимости),
   4 drive, 5 volume.
   ========================================================================== */

import { el, makeKnob, KNOB_SIZE } from './native-controls.js';

const P = { BASS: 0, MID: 1, TREBLE: 2, MIDFREQ: 3, DRIVE: 4, VOLUME: 5 };

export function renderSvt({ params, setParam, onBypass, bypass }) {
  const v = (i) => { const p = params[i]; return p && Number.isFinite(p.value) ? p.value : (p?.def ?? 0); };
  const prm = (i) => params[i] || { min: 0, max: 1, def: 0, value: 0 };
  const setP = (i, x) => { setParam(i, x); if (params[i]) params[i].value = x; };

  const card = el('div', 'slot-card native svt-card' + (bypass ? ' bypassed' : ''));
  card.style.setProperty('--fc', '#c44a62');

  const head = el('div', 'slot-head');
  head.append(el('span', 'slot-name', 'SVT PREAMP'), el('span', 'slot-tag', 'native'));
  const bypassBtn = el('button', 'slot-bypass' + (bypass ? ' on' : ''), 'BYPASS');
  bypassBtn.addEventListener('click', () => onBypass?.(!card.classList.contains('bypassed')));
  head.append(bypassBtn);
  card.append(head);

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
  addKnob(P.BASS, 'Bass', 'dB');
  addKnob(P.MID, 'Mid', 'dB');
  addKnob(P.TREBLE, 'Treble', 'dB');
  addKnob(P.DRIVE, 'Drive', '');
  addKnob(P.VOLUME, 'Volume', 'dB');
  card.append(body);

  return card;
}
