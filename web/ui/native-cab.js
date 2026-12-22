/* ==========================================================================
   MIX.G — UI нативного IR-конвольвера кабинетов (тип "ircab").

   Слева — селектор импульса (список ~/.config/mixg/ir, загрузка своего
   файла) и форма волны импульса; ниже — кнобы MIX / GAIN / PREAMP.
   Справа — визуализация свертки (огибающая импульса).

   Универсальный протокол слота:
     params: [mix, gain, preamp, ir]   (индексы CabIr.h)
   ========================================================================== */

import { el, makeKnob, canvasDpr, KNOB_SIZE } from './native-controls.js';
import { mountInOutMeters } from './native-meter.js';

const P = { MIX: 0, GAIN: 1, PREAMP: 2, IR: 3 };

const KNOBS = [
  { id: P.GAIN,   label: 'Gain',   unit: 'dB' },
  { id: P.PREAMP, label: 'Preamp', unit: 'dB' },
];

async function irList() {
  try { const r = await fetch('/api/ir/list'); return (await r.json()).items || []; }
  catch { return []; }
}

export function renderCabIr({ params, setParam, onBypass, bypass, kind, ch, slotIdx }) {
  const v = (i) => params[i]?.value ?? params[i]?.def ?? 0;
  const prm = (i) => params[i] || { min: 0, max: 1, def: 0 };

  const card = el('div', 'slot-card native cab-ir comp-card' + (bypass ? ' bypassed' : ''));
  const head = el('div', 'slot-head');
  head.append(el('span', 'slot-name', 'CABINET IR'), el('span', 'slot-tag', 'native'));
  const bypassBtn = el('button', 'slot-bypass' + (bypass ? ' on' : ''), 'BYPASS');
  bypassBtn.addEventListener('click', () => onBypass?.(!card.classList.contains('bypassed')));
  head.append(bypassBtn);
  card.append(head);

  // --- Верхняя зона: IN meter → график импульса → OUT meter (как в компрессоре) ---
  const top = el('div', 'lspcomp-top cabir-top');
  const meters = mountInOutMeters({ kind, ch, slotIdx, card, bare: true });
  const graphBox = el('div', 'lspcomp-box graphbox cabir-graph');
  graphBox.append(el('div', 'lspcomp-cap', 'Impulse'));
  const cv = el('canvas', 'lspcomp-cv');
  graphBox.append(cv);
  top.append(meters.in.box, graphBox, meters.out.box);
  card.append(top);

  // --- Селектор импульса (в нижней зоне, секция Impulse) ---
  const selRow = el('div', 'cabir-selrow');
  const sel = el('select', 'native-select cabir-select');
  selRow.append(el('span', 'cabir-label', 'Impulse'), sel);
  const upBtn = el('button', 'cfg-btn-sm cabir-up', 'Load IR…');
  const fileIn = el('input', 'cabir-file');
  fileIn.type = 'file';
  fileIn.accept = '.wav,.WAV,.flac,.aif,.aiff';
  fileIn.style.display = 'none';
  upBtn.addEventListener('click', () => fileIn.click());
  fileIn.addEventListener('change', async () => {
    const f = fileIn.files?.[0];
    if (!f) return;
    const fd = new FormData();
    fd.append('file', f, f.name);
    try {
      const r = await fetch('/api/ir/upload', { method: 'POST', body: fd });
      const j = await r.json();
      if (!j.ok) throw new Error(j.error || 'upload');
      await fillList();
      // новый файл — выбрать по имени
      const items = await irList();
      const idx = items.indexOf(f.name);
      if (idx >= 0) { sel.value = String(idx); applyIr(idx); }
    } catch (e) { /* ignore */ }
    fileIn.value = '';
  });
  selRow.append(upBtn, fileIn);

  const fillList = async () => {
    const items = await irList();
    const cur = Math.round(v(P.IR));
    sel.innerHTML = '';
    if (!items.length) { sel.appendChild(el('option', null, '— no impulses in ~/.config/mixg/ir —')); sel.disabled = true; return; }
    sel.disabled = false;
    items.forEach((name, i) => {
      const o = el('option', null, name.replace(/\.(wav|flac|aif+)$/i, ''));
      o.value = String(i);
      if (i === cur) o.selected = true;
      sel.appendChild(o);
    });
    if (cur >= items.length) { sel.value = '0'; }
  };
  const applyIr = (idx) => {
    if (params[P.IR]) params[P.IR].value = idx;
    setParam?.(P.IR, idx);
    drawIr();
    loadWave(idx);
  };
  sel.addEventListener('change', () => applyIr(Number(sel.value) || 0));

  // --- Нижняя зона: секции Impulse / Levels / Dry-Wet (как в компрессоре) ---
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
      min: p.min, max: p.max, value: v(id), label, unit: unit || '',
      log: !!p.log, size: KNOB_SIZE,
      onChange: (x) => { setParam?.(id, x); if (params[id]) params[id].value = x; },
    });
    body.append(kn);
    return kn;
  };

  const secImp = mkSect('Impulse');
  secImp.body.classList.add('cabir-impbody');
  secImp.body.append(selRow);

  const secLev = mkSect('Levels');
  KNOBS.forEach(k => addKnob(secLev.body, k.id, k.label, k.unit));

  // Dry/Wet: у ircab это параметр mix (0 = сухой, 1 = только импульс).
  const secMix = mkSect('Dry/Wet');
  addKnob(secMix.body, P.MIX, 'Mix', '');

  lower.append(secImp.s, secLev.s, secMix.s);
  card.append(lower);
  const origRemove = card.remove.bind(card);
  card.remove = () => { meters.stop(); origRemove(); };

  // --- Отрисовка: форма волны импульса (пики из /api/ir/wave) + подпись. ---
  const WAVE_BINS = 160;
  let wave = [];          // пики 0..1
  let waveIdx = -1;

  async function loadWave(idx) {
    if (idx === waveIdx) return;
    waveIdx = idx;
    wave = [];
    try {
      const r = await fetch(`/api/ir/wave?idx=${idx}&bins=${WAVE_BINS}`);
      const j = await r.json();
      if (j && Array.isArray(j.peaks)) wave = j.peaks;
    } catch { wave = []; }
    drawIr();
  }

  function drawIr() {
    const { w, h, ctx } = canvasDpr(cv);
    ctx.clearRect(0, 0, w, h);
    ctx.fillStyle = '#0a0a0f'; ctx.fillRect(0, 0, w, h);
    // сетка
    ctx.strokeStyle = '#1e2028'; ctx.lineWidth = 1;
    for (let i = 1; i < 4; ++i) {
      const y = h * i / 4;
      ctx.beginPath(); ctx.moveTo(0, y); ctx.lineTo(w, y); ctx.stroke();
    }
    if (wave.length) {
      const mid = h * 0.5;
      const half = h * 0.42;
      const n = wave.length;
      ctx.fillStyle = '#4fc3f7';
      ctx.globalAlpha = 0.9;
      for (let i = 0; i < n; ++i) {
        const x = (n > 1 ? i / (n - 1) : 0) * w;
        const v = Math.min(1, wave[i] || 0);
        const bh = Math.max(1, v * half);
        const bw = Math.max(1, w / n * 0.7);
        ctx.fillRect(x - bw / 2, mid - bh, bw, bh * 2);
      }
      ctx.globalAlpha = 1;
      // центральная линия
      ctx.strokeStyle = '#2a3244'; ctx.lineWidth = 1;
      ctx.beginPath(); ctx.moveTo(0, mid); ctx.lineTo(w, mid); ctx.stroke();
    }
    // подпись
    const name = sel.options[sel.selectedIndex]?.textContent || '';
    ctx.fillStyle = '#6b7280'; ctx.font = '11px sans-serif'; ctx.textAlign = 'center';
    ctx.fillText(name || 'Cabinet IR', w / 2, h - 6);
  }

  fillList().then(async () => {
    drawIr();
    const cur = Math.round(v(P.IR));
    loadWave(cur);
  });
  return card;
}
