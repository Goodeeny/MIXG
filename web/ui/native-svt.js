/* ==========================================================================
   MIX.G — UI нативного басового преампа Ampeg SVT (ядро "svtpreamp").
   Порт SvtPreampBlock из Bass.G: тональный стек Ampeg (Bass/Mid/Treble) +
   ламповый каскад 12AX7 + кабинетный срез, Dry/Wet.

   Оформление — как у компрессора/гейта:
     верх (lspcomp-top): IN meter → (пусто) → OUT meter;
     низ  (lspcomp-lower): секции (Amp / Tone / Dry/Wet) с кнобами.

   Параметры (svtparam): 0 bass, 1 mid, 2 treble, 3 mid_freq (совместимость),
   4 drive, 5 volume, 6 dry (dB), 7 wet (dB).
   Метры: 0 in, 1 out (дБ).
   ========================================================================== */

import { el, makeKnob, KNOB_SIZE } from './native-controls.js';
import { mountInOutMeters } from './native-meter.js';

const P = { BASS: 0, MID: 1, TREBLE: 2, MIDFREQ: 3, DRIVE: 4, VOLUME: 5, DRY: 6, WET: 7 };

export function renderSvt({ params, setParam, onBypass, bypass, kind, ch, slotIdx }) {
  const v = (i) => { const p = params[i]; return p && Number.isFinite(p.value) ? p.value : (p?.def ?? 0); };
  const prm = (i) => params[i] || { min: 0, max: 1, def: 0, value: 0 };
  const setP = (i, x) => { setParam(i, x); if (params[i]) params[i].value = x; };

  const card = el('div', 'slot-card native svt-card comp-card' + (bypass ? ' bypassed' : ''));
  card.style.setProperty('--fc', '#c44a62');

  const head = el('div', 'slot-head');
  head.append(el('span', 'slot-name', 'SVT PREAMP'), el('span', 'slot-tag', 'native'));
  const bypassBtn = el('button', 'slot-bypass' + (bypass ? ' on' : ''), 'BYPASS');
  bypassBtn.addEventListener('click', () => onBypass?.(!card.classList.contains('bypassed')));
  head.append(bypassBtn);
  card.append(head);

  /* ---------- верхняя зона: IN meter + OUT meter (как в компрессоре) ---------- */
  const top = el('div', 'lspcomp-top ampsim-top');
  const meters = mountInOutMeters({ kind, ch, slotIdx, card, bare: true });
  const spacer = el('div', 'lspcomp-box ampsim-spacer');
  top.append(meters.in.box, spacer, meters.out.box);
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
  addKnob(secAmp.body, P.DRIVE, 'Drive', '');
  addKnob(secAmp.body, P.VOLUME, 'Volume', 'dB');

  const secTone = mkSect('Tone');
  addKnob(secTone.body, P.BASS, 'Bass', 'dB');
  addKnob(secTone.body, P.MID, 'Mid', 'dB');
  addKnob(secTone.body, P.TREBLE, 'Treble', 'dB');

  const secMix = mkSect('Dry/Wet');
  addKnob(secMix.body, P.DRY, 'Dry', 'dB');
  addKnob(secMix.body, P.WET, 'Wet', 'dB');

  lower.append(secAmp.s, secTone.s, secMix.s);
  card.append(lower);

  const origRemove = card.remove.bind(card);
  card.remove = () => { meters.stop(); origRemove(); };
  return card;
}
