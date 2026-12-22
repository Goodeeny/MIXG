/* ==========================================================================
   MIX.G — UI нативного компрессора lspcomp (стиль LSP Compressor Mono).

   Верх (слева направо):
     IN meter → THRESHOLD fader → Compression graph (квадрат, сетка 8×8
     по 12 дБ от -inf до +24 дБ) → GR meter → SC meter → OUT meter →
     IN GAIN → OUT GAIN.
   Низ:
     SIDECHAIN (mode) → COMPRESSOR (ratio, knee, makeup, attack, release,
     hold) → MIX (dry, wet, dry/wet).

   Параметры — из src/dsp/LspComp.h (индексы):
     0 attack_threshold, 1 release_threshold, 2 attack_time, 3 release_time,
     4 hold_time, 5 ratio, 6 knee, 7 makeup, 8 boost_threshold, 9 boost_amount,
     10 mode (0 Down, 1 Up, 2 Boost), 11 input_gain, 12 output_gain,
     13 dry, 14 wet.
   Метры: 0 gain_reduction, 1 envelope. Plot 0: Transfer.
   ========================================================================== */

import { el, makeKnob, canvasDpr, KNOB_SIZE } from './native-controls.js';
import { api } from './api-client.js';

const P = {
  ATK_THR: 0, REL_THR: 1, ATK: 2, REL: 3, HOLD: 4, RATIO: 5, KNEE: 6,
  MAKEUP: 7, BOOST_THR: 8, BOOST_AMT: 9, MODE: 10, IN_GAIN: 11,
  OUT_GAIN: 12, DRY: 13, WET: 14,
};

/* ---------- SVG-кноб макета (для IN/OUT GAIN в узких колонках) ---------- */
function polar(cx, cy, r, deg) {
  const a = (deg - 90) * Math.PI / 180;
  return { x: cx + r * Math.cos(a), y: cy + r * Math.sin(a) };
}
function describeArc(cx, cy, r, start, end) {
  const s = polar(cx, cy, r, start), e = polar(cx, cy, r, end);
  const large = Math.abs(end - start) > 180 ? 1 : 0;
  return `M ${s.x.toFixed(2)} ${s.y.toFixed(2)} A ${r} ${r} 0 ${large} 1 ${e.x.toFixed(2)} ${e.y.toFixed(2)}`;
}
function miniKnobHtml({ value = 0, min = 0, max = 1, color = '#3da5e0', size = 52 }) {
  const r = size / 2 - 6, cx = size / 2, cy = size / 2;
  const a0 = -135, a1 = 135;
  const n = Math.max(0, Math.min(1, (value - min) / (max - min || 1)));
  const sweep = a0 + (a1 - a0) * n;
  const p = polar(cx, cy, r - 2, sweep);
  return `<svg width="${size}" height="${size}" viewBox="0 0 ${size} ${size}">
    <circle cx="${cx}" cy="${cy}" r="${r + 4}" fill="#232830" stroke="#3b434f" stroke-width="1"/>
    <path d="${describeArc(cx, cy, r, a0, a1)}" fill="none" stroke="#2f3641" stroke-width="3" stroke-linecap="round"/>
    <path d="${describeArc(cx, cy, r, a0, sweep)}" fill="none" stroke="${color}" stroke-width="3" stroke-linecap="round"/>
    <circle cx="${cx}" cy="${cy}" r="${r - 7}" fill="#2c323c" stroke="#1a1e25" stroke-width="1"/>
    <line x1="${cx}" y1="${cy}" x2="${p.x}" y2="${p.y}" stroke="${color}" stroke-width="2" stroke-linecap="round"/>
  </svg>`;
}

function fmtDb(v) {
  if (!Number.isFinite(v) || v <= -200) return '-inf';
  return (v > 0 ? '+' : '') + v.toFixed(2);
}

export function renderLspComp({ params, setParam, onBypass, bypass, kind, ch, slotIdx, host, label = 'LSP Compressor', type = 'lspcomp' }) {
  const prm = (i) => params[i] || { min: 0, max: 1, def: 0, value: 0 };
  const v = (i) => { const p = params[i]; return p && Number.isFinite(p.value) ? p.value : (p?.def ?? 0); };
  const setP = (i, x) => { setParam(i, x); if (params[i]) params[i].value = x; };

  const card = el('div', 'slot-card lsp-card lspcomp-card' + (bypass ? ' bypassed' : ''));

  /* ---------- шапка ---------- */
  const head = el('div', 'slot-head');
  head.append(el('span', 'lsp-brand', '◈ LSP'), el('span', 'slot-name', label),
              el('span', 'slot-tag', 'native'));
  const bypassBtn = el('button', 'slot-bypass' + (bypass ? ' on' : ''), 'BYPASS');
  bypassBtn.addEventListener('click', () => onBypass?.(!card.classList.contains('bypassed')));
  head.append(bypassBtn);
  card.append(head);

  /* ---------- верхняя зона ---------- */
  const top = el('div', 'lspcomp-top');

  const mkBox = (cls, capText, color) => {
    const b = el('div', 'lspcomp-box ' + cls);
    if (capText) {
      const c = el('div', 'lspcomp-cap', capText);
      if (color) c.style.color = color;
      b.append(c);
    }
    return b;
  };
  const mkMeter = (id, color) => {
    const box = mkBox('meterbox', id, color);
    const col = el('div', 'lspcomp-metercol');
    const bar = el('div', 'lspcomp-mbar');
    const val = el('div', 'lspcomp-val', '0.0');
    col.append(bar, val);
    box.append(col);
    return { box, bar, val };
  };

  // 1) IN meter
  const mIn = mkMeter('IN', '#e25353');
  // 2) THRESHOLD fader
  const thrBox = mkBox('fadercol', 'THR');
  const thrScale = el('div', 'lspcomp-fscale');
  const thrLbls = el('div', 'lspcomp-flbls');
  ['0', '-6', '-12', '-24', '-36', '-48', '-60'].forEach(t => thrLbls.append(el('span', null, t)));
  const thrTrack = el('div', 'lspcomp-ftrack');
  const thrFill = el('div', 'lspcomp-ffill');
  const thrCap = el('div', 'lspcomp-fcap');
  thrTrack.append(thrFill, thrCap);
  thrScale.append(thrLbls, thrTrack);
  const thrVal = el('div', 'lspcomp-fval', '-12.0 dB');
  thrBox.append(thrScale, thrVal);
  // 3) Compression graph
  const graphBox = mkBox('graphbox', 'Compression');
  const cv = el('canvas', 'lspcomp-cv');
  graphBox.append(cv);
  // 4) GR / 5) SC / 6) OUT
  const mGr = mkMeter('GR', '#3da5e0');
  const mSc = mkMeter('SC', '#d98a3f');
  const mOut = mkMeter('OUT', '#e25353');
  // 7) IN GAIN / 8) OUT GAIN
  const inGainBox = mkBox('gainbox', 'IN GAIN');
  const outGainBox = mkBox('gainbox', 'OUT GAIN');
  const inGainHost = el('div', 'lspcomp-gaincol');
  const outGainHost = el('div', 'lspcomp-gaincol');
  inGainBox.append(inGainHost);
  outGainBox.append(outGainHost);

  top.append(mIn.box, thrBox, graphBox, mGr.box, mSc.box, mOut.box, inGainBox, outGainBox);
  card.append(top);

  /* ---------- фейдер THRESHOLD (attack_threshold, -60..0) ---------- */
  const thrRng = { min: prm(P.ATK_THR).min ?? -60, max: prm(P.ATK_THR).max ?? 0 };
  let thrValue = v(P.ATK_THR);
  const setThrDom = (val) => {
    thrValue = val;
    const pos = Math.max(0, Math.min(1, (val - thrRng.min) / (thrRng.max - thrRng.min || 1)));
    thrCap.style.bottom = `calc(${pos * 100}% - 6px)`;
    thrFill.style.height = `${pos * 100}%`;
    thrVal.textContent = `${val.toFixed(1)} dB`;
  };
  setThrDom(thrValue);
  {
    let drag = null;
    const fromY = (clientY) => {
      const r = thrTrack.getBoundingClientRect();
      const f = 1 - (clientY - r.top) / Math.max(1, r.height);
      return thrRng.min + Math.max(0, Math.min(1, f)) * (thrRng.max - thrRng.min);
    };
    thrTrack.addEventListener('pointerdown', (e) => {
      e.preventDefault(); e.stopPropagation();
      drag = e.pointerId;
      try { thrTrack.setPointerCapture(e.pointerId); } catch { /* ignore */ }
      const val = fromY(e.clientY);
      setThrDom(val); setP(P.ATK_THR, val); redraw();
    });
    thrTrack.addEventListener('pointermove', (e) => {
      if (drag !== e.pointerId) return;
      const val = fromY(e.clientY);
      setThrDom(val); setP(P.ATK_THR, val); redraw();
    });
    const up = (e) => { if (drag === e.pointerId) drag = null; };
    thrTrack.addEventListener('pointerup', up);
    thrTrack.addEventListener('pointercancel', up);
  }

  /* ---------- IN/OUT GAIN: кноб SVG + drag ---------- */
  const mkGain = (hostEl, idx) => {
    const p = prm(idx);
    const svg = el('div', 'lspcomp-gainsvg');
    const val = el('div', 'lspcomp-gval');
    hostEl.append(svg, val);
    const draw = (x) => {
      svg.innerHTML = miniKnobHtml({ value: x, min: p.min, max: p.max, color: '#3da5e0', size: 52 });
      val.textContent = fmtDb(x) + ' dB';
    };
    draw(v(idx));
    let st = null;
    svg.addEventListener('pointerdown', (e) => {
      e.preventDefault(); e.stopPropagation();
      st = { id: e.pointerId, y: e.clientY, val: v(idx) };
      try { svg.setPointerCapture(e.pointerId); } catch { /* ignore */ }
    });
    svg.addEventListener('pointermove', (e) => {
      if (!st || st.id !== e.pointerId) return;
      const span = p.max - p.min;
      const x = Math.max(p.min, Math.min(p.max, st.val + (st.y - e.clientY) / 160 * span));
      setP(idx, x); draw(x);
    });
    const up = (e) => { if (st && st.id === e.pointerId) st = null; };
    svg.addEventListener('pointerup', up);
    svg.addEventListener('pointercancel', up);
    return { draw, val, svg };
  };
  const inGain = mkGain(inGainHost, P.IN_GAIN);
  const outGain = mkGain(outGainHost, P.OUT_GAIN);

  /* ---------- нижняя зона: SIDECHAIN → COMPRESSOR → MIX ---------- */
  const lower = el('div', 'lspcomp-lower');

  const mkSect = (title) => {
    const s = el('div', 'lspcomp-sect');
    s.append(el('div', 'lspcomp-scap', title));
    const body = el('div', 'lspcomp-sbody');
    s.append(body);
    return { s, body };
  };
  const addKnob = (body, opt) => {
    const p = prm(opt.id);
    const kn = makeKnob({
      min: p.min, max: p.max, value: v(opt.id), label: opt.label, unit: opt.unit || '',
      log: !!p.log, size: KNOB_SIZE, hint: p.desc || '',
      onChange: (x) => { setP(opt.id, x); redraw(); },
    });
    body.append(kn);
    return kn;
  };

  // SIDECHAIN: mode select + listen (boost threshold/amount — для режима Boost)
  const secSc = mkSect('Sidechain');
  {
    const f = el('div', 'lspcomp-field');
    f.append(el('div', 'lspcomp-flbl', 'Mode'));
    const sel = el('select', 'lspcomp-select');
    [['Down', 0], ['Up', 1], ['Boost', 2]].forEach(([nm, id]) => {
      const o = document.createElement('option'); o.value = String(id); o.textContent = nm;
      if (Math.round(v(P.MODE)) === id) o.selected = true;
      sel.append(o);
    });
    sel.addEventListener('change', () => setP(P.MODE, Number(sel.value)));
    f.append(sel);
    secSc.body.append(f);
    // Boost-параметры (только для Boost-режима — показываем всегда, как в ядре)
    addKnob(secSc.body, { id: P.BOOST_THR, label: 'Boost Thr', unit: 'dB' });
    addKnob(secSc.body, { id: P.BOOST_AMT, label: 'Boost Amt', unit: 'dB' });
  }

  // COMPRESSOR: ratio, knee, makeup, attack, release, hold (+ release threshold)
  const secComp = mkSect('Compressor');
  addKnob(secComp.body, { id: P.RATIO, label: 'Ratio' });
  addKnob(secComp.body, { id: P.KNEE, label: 'Knee', unit: 'dB' });
  addKnob(secComp.body, { id: P.MAKEUP, label: 'Makeup', unit: 'dB' });
  addKnob(secComp.body, { id: P.ATK, label: 'Attack', unit: 'ms' });
  addKnob(secComp.body, { id: P.REL, label: 'Release', unit: 'ms' });
  addKnob(secComp.body, { id: P.HOLD, label: 'Hold', unit: 'ms' });
  addKnob(secComp.body, { id: P.REL_THR, label: 'Release Thr', unit: 'dB' });

  // MIX: dry, wet (dB) + Dry/Wet (%) — 0% = чистый dry, 100% = чистый wet;
  // управляет параметром dry (wet остаётся как есть).
  const secMix = mkSect('Mix');
  const dryKnob = addKnob(secMix.body, { id: P.DRY, label: 'Dry', unit: 'dB' });
  const wetKnob = addKnob(secMix.body, { id: P.WET, label: 'Wet', unit: 'dB' });
  let mixPct = 100;
  const mixKnob = makeKnob({
    min: 0, max: 100, value: mixPct, label: 'Dry/Wet', unit: '%', size: KNOB_SIZE,
    onChange: (pct) => {
      mixPct = pct;
      // 100% → dry = -80 dB (только wet); 0% → dry = wet (равные уровни, сумма dry+wet)
      const wetDb = v(P.WET);
      const dryDb = -80 + (pct / 100) * (wetDb + 80);
      setP(P.DRY, dryDb);
      if (dryKnob?.setValue) dryKnob.setValue(dryDb);
    },
  });
  secMix.body.append(mixKnob);

  lower.append(secSc.s, secComp.s, secMix.s);
  card.append(lower);

  /* ---------- график Compression (8×8 квадратных ячеек, 12 дБ) ---------- */
  const TICKS = ['-inf', -60, -48, -36, -24, -12, 0, 12, 24];
  let plotData = [];
  let plotMode = null;

  const drawTransfer = () => {
    const { w, h, ctx } = canvasDpr(cv);
    ctx.clearRect(0, 0, w, h);
    ctx.fillStyle = '#232830'; ctx.fillRect(0, 0, w, h);

    const N = 8, HI = 24;
    const l = 34, r = 10, t = 10, b = 22;
    const availW = w - l - r, availH = h - t - b;
    const cell = Math.min(availW / N, availH / N);      // квадратная ячейка
    const S = cell * N;
    const x0 = l + (availW - S) / 2, y0 = t + (availH - S) / 2;

    // i=0 → -inf (край), i=1 → -60, i=8 → +24 (шаг 12 дБ)
    const pos = d => (d == null) ? 0 : Math.min(N, Math.max(0, 1 + (d + 60) / 12));
    const X = d => x0 + pos(d) * cell;
    const Y = d => y0 + S - pos(d) * cell;

    // сетка
    ctx.strokeStyle = '#2c333e'; ctx.lineWidth = 1;
    for (let i = 0; i <= N; i++) {
      const x = x0 + i * cell, y = y0 + i * cell;
      ctx.beginPath(); ctx.moveTo(x, y0); ctx.lineTo(x, y0 + S); ctx.stroke();
      ctx.beginPath(); ctx.moveTo(x0, y); ctx.lineTo(x0 + S, y); ctx.stroke();
    }
    // подписи
    ctx.fillStyle = '#6a7380'; ctx.font = '9px monospace';
    for (let i = 0; i <= N; i++) {
      const tv = TICKS[i];
      const txt = (typeof tv === 'number') ? (tv > 0 ? '+' + tv : String(tv)) : tv;
      const x = x0 + i * cell, y = y0 + S - i * cell;
      ctx.textAlign = 'right'; ctx.textBaseline = 'middle'; ctx.fillText(txt, x0 - 4, y);
      ctx.textAlign = 'center'; ctx.textBaseline = 'top'; ctx.fillText(txt, x, y0 + S + 4);
    }
    // диагональ 1:1
    ctx.strokeStyle = '#3a4250'; ctx.lineWidth = 1;
    ctx.beginPath(); ctx.moveTo(x0, y0 + S); ctx.lineTo(x0 + S, y0); ctx.stroke();

    // кривая: из ядра (plot Transfer: -60..0) либо локальная демо-модель
    ctx.strokeStyle = '#1fb6d9'; ctx.lineWidth = 2.2; ctx.beginPath();
    if (plotData.length > 1) {
      const n = plotData.length;
      for (let i = 0; i < n; i++) {
        const inDb = -60 + 60 * (i / (n - 1));
        const out = Math.max(-60, Math.min(HI, plotData[i]));
        const px = X(inDb), py = Y(out);
        i ? ctx.lineTo(px, py) : ctx.moveTo(px, py);
      }
    } else {
      const thr = thrValue, ratio = Math.max(1, v(P.RATIO));
      ctx.moveTo(x0, y0 + S);
      for (let d = -60; d <= HI; d += 0.5) {
        let out = d;
        if (d > thr) out = thr + (d - thr) / ratio;
        out = Math.max(-60, Math.min(HI, out));
        ctx.lineTo(X(d), Y(out));
      }
    }
    ctx.stroke();
  };

  /* ---------- метры (полосы-сегменты) ---------- */
  const mkBars = (m) => {
    m.bar.innerHTML = '';
    const n = 36;
    const arr = [];
    for (let i = 0; i < n; i++) {
      const b = document.createElement('i');
      b.className = 'lspcomp-mseg';
      m.bar.append(b);
      arr.push(b);
    }
    return arr;
  };
  const barsIn = mkBars(mIn), barsGr = mkBars(mGr), barsSc = mkBars(mSc), barsOut = mkBars(mOut);
  const setBars = (arr, frac, color) => {
    const n = arr.length;
    for (let i = 0; i < n; i++) {
      const on = (i / n) < frac;
      arr[i].style.background = on ? color : '';
      arr[i].style.opacity = on ? '1' : '';
    }
  };
  // demo (до прихода метров)
  setBars(barsIn, 0.5, '#e25353');
  setBars(barsGr, 0.2, '#3da5e0');
  setBars(barsSc, 0.6, '#d98a3f');
  setBars(barsOut, 0.4, '#e25353');

  /* ---------- опрос метрик/графика ---------- */
  let alive = true, tMeter = 0, tPlot = 0, wasConnected = false;
  const dbFrac = (db) => Math.max(0, Math.min(1, ((db + 60) / 60)));   // -60..0 → 0..1
  const grFrac = (db) => Math.max(0, Math.min(1, Math.abs(db) / 60));

  const pollMeter = async () => {
    if (!alive) return;
    if (card.isConnected) wasConnected = true;
    else if (wasConnected) { alive = false; return; }
    try {
      const r = await api.slotMeters(kind, ch, slotIdx);
      const m = r?.meters || [];
      // meters: [gain_reduction (0..-db), envelope (dB)]
      const gr = typeof m[0] === 'number' ? m[0] : 0;
      const env = typeof m[1] === 'number' ? m[1] : -120;
      mGr.val.textContent = gr.toFixed(2); mGr.val.classList.add('neg');
      mSc.val.textContent = env.toFixed(2);
      mIn.val.textContent = env.toFixed(2);
      mOut.val.textContent = (env + gr).toFixed(2);
      setBars(barsGr, grFrac(gr), '#3da5e0');
      setBars(barsSc, dbFrac(env), '#d98a3f');
      setBars(barsIn, dbFrac(env), '#e25353');
      setBars(barsOut, dbFrac(env + gr), '#e25353');
    } catch { /* ignore */ }
    if (alive) tMeter = setTimeout(pollMeter, 90);
  };
  const loadPlot = async () => {
    try {
      const r = await api.slotPlots(kind, ch, slotIdx);
      const list = r?.plots || [];
      if (!list.length) return;
      plotMode = list[0];
      const d = await api.slotPlot(kind, ch, slotIdx, plotMode.index, plotMode.points || 256);
      if (d?.data?.length) { plotData = d.data; drawTransfer(); }
    } catch { /* ignore */ }
  };
  const pollPlot = async () => {
    if (!alive) return;
    if (card.isConnected) wasConnected = true;
    else if (wasConnected) { alive = false; return; }
    if (plotMode) {
      try {
        const d = await api.slotPlot(kind, ch, slotIdx, plotMode.index, plotMode.points || 256);
        if (d?.data?.length) { plotData = d.data; drawTransfer(); }
      } catch { /* ignore */ }
    }
    if (alive) tPlot = setTimeout(pollPlot, 500);
  };
  const redraw = () => drawTransfer();

  loadPlot().then(() => { drawTransfer(); });
  drawTransfer();
  tMeter = setTimeout(pollMeter, 30);
  tPlot = setTimeout(pollPlot, 600);

  const origRemove = card.remove.bind(card);
  card.remove = () => { alive = false; clearTimeout(tMeter); clearTimeout(tPlot); origRemove(); };
  return card;
}
