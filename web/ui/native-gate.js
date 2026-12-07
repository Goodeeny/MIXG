/* ==========================================================================
   MIX.G — UI нативного Gate (как в livemixer).

   Слева — вертикальный слайдер Threshold (шкала дБ).
   В центре — график ПЕРЕНОСА (transfer curve): X = вход, Y = выход,
     изгиб на пороге (зона/гистерезис), пунктир порога, живая точка
     текущего вход/выход.
   Справа — вертикальная полоса GR (gain reduction).
   Внизу — кнобы Range / Attack / Hold / Release / Zone / Hyst.

   Универсальный протокол слота:
     params: [threshold, range, attack, release, hold, zone, hyst]
     meters: [grDb, envDb, open]
   ========================================================================== */

import { el, makeKnob, startSlotMeters, canvasDpr, dB_MIN, dB_MAX, dbToFrac, KNOB_SIZE } from './native-controls.js';

// id параметров (совпадают с Gate.h gateparam)
const P = { THR: 0, RANGE: 1, ATK: 2, REL: 3, HOLD: 4, ZONE: 5, HYST: 6 };

const KNOBS = [
  { id: P.RANGE, label: 'Range',   unit: 'dB', step: 1 },
  { id: P.ATK,   label: 'Attack',  unit: 'ms' },
  { id: P.HOLD,  label: 'Hold',    unit: 'ms', step: 1 },
  { id: P.REL,   label: 'Release', unit: 'ms' },
  { id: P.ZONE,  label: 'Zone' },
  { id: P.HYST,  label: 'Hyst' },
];

export function renderGate({ params, setParam, onBypass, bypass, kind, ch, slotIdx, host }) {
  const v = (i) => params[i]?.value ?? 0;
  const prm = (i) => params[i] || { min: 0, max: 1, def: 0 };

  const card = el('div', 'slot-card native gate' + (bypass ? ' bypassed' : ''));

  const head = el('div', 'slot-head');
  head.append(el('span', 'slot-name', 'GATE'), el('span', 'slot-tag', 'native'));
  const grReadout = el('span', 'gate-ro', 'GR 0.0 dB');
  head.append(grReadout);
  const bypassBtn = el('button', 'slot-bypass' + (bypass ? ' on' : ''), 'BYPASS');
  bypassBtn.addEventListener('click', () => onBypass?.(!bypass));
  head.append(bypassBtn);
  card.append(head);

  // --- тело: Threshold | график | кнобы ---
  const body = el('div', 'gate-body');

  // Верт. Threshold
  const thrWrap = el('div', 'gate-thr');
  const thrScale = el('div', 'gate-scale');
  ['0','-20','-40','-60','-80'].forEach(t => thrScale.appendChild(el('span', null, t)));
  const thrRange = el('input', 'gate-thr-range');
  thrRange.type = 'range';
  thrRange.min = String(dB_MIN); thrRange.max = String(dB_MAX); thrRange.step = '1';
  thrRange.value = String(Math.round(v(P.THR)));
  thrRange.setAttribute('orient', 'vertical');
  thrRange.addEventListener('input', () => {
    const x = Number(thrRange.value);
    setParam(P.THR, x); params[P.THR].value = x; redraw();
  });
  thrWrap.append(thrScale, thrRange);
  body.append(thrWrap);

  // График
  const graphBox = el('div', 'gate-graph');
  const cv = el('canvas', 'gate-cv');
  graphBox.append(cv);
  body.append(graphBox);

  // Кнобы
  const knobsHost = el('div', 'gate-knobs');
  const knobRefs = {};
  KNOBS.forEach(k => {
    const p = prm(k.id);
    const kn = makeKnob({
      min: p.min, max: p.max, value: v(k.id), label: k.label, unit: k.unit || '',
      log: !!p.log, size: KNOB_SIZE,
      onChange: (x) => { setParam(k.id, k.step ? Math.round(x) / k.step * k.step : x); params[k.id].value = x; redraw(); }
    });
    if (k.step) kn.setStep(k.step);
    knobsHost.appendChild(kn);
    knobRefs[k.id] = kn;
  });
  body.append(knobsHost);
  card.append(body);

  // --- отрисовка ---
  let inDb = -120, grDb = 0, open = false;
  let visIn = -120, visGr = 0;

  const draw = () => {
    const { w, h, ctx } = canvasDpr(cv);
    const STRIP_W = 26, GAP = 10;
    const size = Math.max(180, Math.min(w - (STRIP_W + GAP) * 2, h));
    ctx.clearRect(0, 0, w, h);
    ctx.fillStyle = '#0a0a0f'; ctx.fillRect(0, 0, w, h);

    const inX0 = 0, gx0 = STRIP_W + GAP, gx1 = gx0 + size, grX0 = gx1 + GAP;
    const vTop = 16, vBot = size - 10, H = size;

    visIn += ((inDb > -100 ? inDb : -120) - visIn) * 0.35;
    visGr += (grDb - visGr) * 0.5;

    // вертикальные полосы IN и GR
    const strip = (px, frac, col, label) => {
      ctx.fillStyle = '#12141a'; ctx.fillRect(px, vTop, STRIP_W, vBot - vTop);
      ctx.strokeStyle = '#2a2a36'; ctx.strokeRect(px + 0.5, vTop + 0.5, STRIP_W - 1, vBot - vTop - 1);
      const hgt = Math.max(0, (vBot - vTop) * frac);
      if (hgt > 0) { ctx.fillStyle = col; ctx.fillRect(px + 1, vBot - hgt, STRIP_W - 2, hgt); }
      ctx.fillStyle = '#8b909a'; ctx.font = '10px sans-serif';
      ctx.textAlign = 'center'; ctx.textBaseline = 'bottom';
      ctx.fillText(label, px + STRIP_W / 2, vTop - 3);
    };
    strip(inX0, visIn > -100 ? dbToFrac(visIn) : 0, open ? '#4fc3f7' : '#ff9f43', 'IN');
    strip(grX0, Math.min(1, Math.abs(visGr) / 80), '#ff6b6b', 'GR');
    grReadout.textContent = `GR ${visGr.toFixed(1)} dB`;

    // график переноса
    const padL = 30, padB = 22, padT = 10, padR = 8;
    const x0 = gx0 + padL, x1 = gx1 - padR, y0 = padT, y1 = H - padB;
    const dx = (db) => x0 + dbToFrac(db) * (x1 - x0);
    const dy = (db) => y1 - dbToFrac(db) * (y1 - y0);

    ctx.strokeStyle = '#1e2028'; ctx.lineWidth = 1;
    for (let db = 0; db >= -80; db -= 20) {
      ctx.beginPath(); ctx.moveTo(x0, dy(db)); ctx.lineTo(x1, dy(db)); ctx.stroke();
      ctx.beginPath(); ctx.moveTo(dx(db), y0); ctx.lineTo(dx(db), y1); ctx.stroke();
      ctx.fillStyle = '#5b606a'; ctx.font = '9px sans-serif';
      ctx.textAlign = 'right'; ctx.textBaseline = 'middle'; ctx.fillText(String(db), x0 - 4, dy(db));
      ctx.textAlign = 'center'; ctx.textBaseline = 'top'; ctx.fillText(String(db), dx(db), y1 + 3);
    }
    // диагональ
    ctx.save(); ctx.setLineDash([2, 4]); ctx.strokeStyle = '#2a2c34';
    ctx.beginPath(); ctx.moveTo(dx(-80), dy(-80)); ctx.lineTo(dx(0), dy(0)); ctx.stroke(); ctx.restore();

    const thr = Number(thrRange.value);
    const rng = knobRefs[P.RANGE]?.getValue() ?? 40;
    const zone = knobRefs[P.ZONE]?.getValue() ?? 0;
    const hyst = knobRefs[P.HYST]?.getValue() ?? 0;

    // кривая переноса
    const curve = (inp) => {
      const zStart = thr - Math.abs(thr) * zone;
      if (inp >= thr) return inp;
      if (inp <= zStart) return Math.max(dB_MIN, inp - rng);
      const k = (inp - zStart) / Math.max(1e-3, thr - zStart);
      return Math.max(dB_MIN, inp - rng * (1 - k));
    };
    ctx.strokeStyle = '#3ddc84'; ctx.lineWidth = 2; ctx.beginPath();
    for (let i = 0; i <= 160; ++i) {
      const idb = dB_MIN + (dB_MAX - dB_MIN) * i / 160;
      const px = dx(idb), py = dy(curve(idb));
      i ? ctx.lineTo(px, py) : ctx.moveTo(px, py);
    }
    ctx.stroke();

    // порог
    ctx.save(); ctx.setLineDash([4, 3]); ctx.strokeStyle = '#ffd54f'; ctx.lineWidth = 1.5;
    ctx.beginPath(); ctx.moveTo(dx(thr), y0); ctx.lineTo(dx(thr), y1); ctx.stroke(); ctx.restore();
    ctx.fillStyle = '#ffd54f'; ctx.font = '11px sans-serif'; ctx.textAlign = 'left'; ctx.textBaseline = 'top';
    ctx.fillText('Thr ' + thr.toFixed(0), Math.max(x0 + 2, Math.min(dx(thr) + 4, x1 - 46)), y0 + 2);

    // живая точка вход/выход
    if (visIn > -100) {
      const px = dx(visIn), py = dy(curve(visIn));
      ctx.beginPath(); ctx.arc(px, py, 4, 0, 7);
      ctx.fillStyle = open ? '#3ddc84' : '#ff9f43'; ctx.fill();
    }
    ctx.textAlign = 'start'; ctx.textBaseline = 'alphabetic';
  };

  const redraw = () => draw();
  draw();

  const stopMeters = startSlotMeters(kind, ch, slotIdx, host || card, (meters) => {
    grDb = meters[0] ?? 0;
    inDb = meters[1] ?? -120;
    open = (meters[2] ?? 0) > 0.5;
    redraw();
  });

  const origRemove = card.remove.bind(card);
  card.remove = () => { stopMeters && stopMeters(); origRemove(); };
  return card;
}
