/* ==========================================================================
   MIX.G — UI нативного компрессора R_COMPRESSOR (ядро "rcomp").

   Алгоритм RMS-детектора + knee (см. src/dsp/RComp.h). Тот же каркас,
   что у "comp": верх — IN meter → THR fader → Levels → Compression graph →
   GR/SC/OUT; низ — Sidechain → Compressor → Detector/Dry-Wet.

   Параметры (rcompparam): 0 threshold, 1 ratio, 2 attack, 3 release,
   4 pre_comp, 5 knee, 6 rms_size, 7 lowpass (детектор), 8 hipass (детектор),
   9 auto_makeup, 10 auto_release, 11 legacy (ветка knee), 12 makeup,
   13 dry, 14 wet, 15 limiter.
   Метры: 0 gr, 1 env, 2 in, 3 sc, 4 out.
   ========================================================================== */

import { el, makeKnob, canvasDpr, KNOB_SIZE } from './native-controls.js';
import { api, meterPollMs } from './api-client.js';

const P = {
  THR: 0, RATIO: 1, ATK: 2, REL: 3, PRECOMP: 4, KNEE: 5, RMS: 6,
  LP: 7, HP: 8, AUTO_MK: 9, AUTO_REL: 10, LEGACY: 11, MAKEUP: 12,
  DRY: 13, WET: 14, LIMITER: 15,
};

/* --- единая шкала dB → 0..1 (8 ячеек по 12 дБ от -inf(-72) до +24) --- */
const CELLS = 8, CELL_DB = 12, SCALE_LO = -72, SCALE_HI = 24;
const clamp01 = (x) => Math.max(0, Math.min(1, x));
const fracOfDb = (d) => {
  if (!Number.isFinite(d)) d = -120;
  const pos = 1 + (d - (-60)) / CELL_DB;     // -inf(≤-72)→0, -60→1, 0→6, +24→8
  return clamp01(pos / CELLS);
};
const dbOfFrac = (f) => (clamp01(f) * CELLS - 1) * CELL_DB - 60;   // 0→-72, .125→-60, .75→0, 1→24

const TICKS = ['-inf', -60, -48, -36, -24, -12, 0, 12, 24];

function fmtDb(v) {
  if (!Number.isFinite(v) || v <= -100) return '-inf';
  return (v > 0 ? '+' : '') + v.toFixed(1);
}

export function renderRcomp({ params, setParam, onBypass, bypass, kind, ch, slotIdx, host,
                           sc = null, scSources = null, onSidechain = null }) {
  const prm = (i) => params[i] || { min: 0, max: 1, def: 0, value: 0 };
  const v = (i) => { const p = params[i]; return p && Number.isFinite(p.value) ? p.value : (p?.def ?? 0); };
  const setP = (i, x) => { setParam(i, x); if (params[i]) params[i].value = x; };

  const card = el('div', 'slot-card native comp-card' + (bypass ? ' bypassed' : ''));
  card.style.setProperty('--fc', '#5ac1fe');

  /* ---------- шапка ---------- */
  const head = el('div', 'slot-head');
  head.append(el('span', 'slot-name', 'R_COMPRESSOR'), el('span', 'slot-tag', 'native'));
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

  const mIn = mkMeter('IN', '#e25353');

  // THRESHOLD: фейдер (как у канала) + шкала Compression (-inf..+24)
  const thrBox = mkBox('fadercol', 'THR');
  thrBox.classList.add('comp-thrbox');
  const thrArea = el('div', 'comp-thr-area');
  const thrScale = el('div', 'comp-thr-scale');
  const tickEls = [];
  TICKS.forEach((t, i) => {
    const sp = el('span', 'comp-thr-tick' + (t === 0 ? ' minor' : ''), '');
    const txt = (typeof t === 'number') ? (t > 0 ? '+' + t : String(t)) : t;
    sp.textContent = txt;
    sp.style.bottom = `calc(${(i / (TICKS.length - 1)) * 100}% - 5px)`;
    thrScale.append(sp);
    tickEls.push(sp);
  });
  const thrFader = el('div', 'comp-thr-fader fader-fill-wrap');
  const thrTrack = el('div', 'fader-track');
  const thrFill = el('div', 'fader-fill');
  const thrZero = el('div', 'fader-zero');
  const thrCap = el('div', 'fader-cap comp-thr-cap');
  thrZero.style.bottom = `${fracOfDb(0) * 100}%`;
  thrFader.append(thrTrack, thrFill, thrZero, thrCap);
  thrArea.append(thrScale, thrFader);
  const thrVal = el('div', 'lspcomp-fval', '-18.0 dB');
  thrBox.append(thrArea, thrVal);

  // Levels: пики сигнала (IN/OUT, GR, SC) — рядом с графиком Compression
  const waveBox = mkBox('graphbox comp-wavebox', 'Levels');
  const waveCv = el('canvas', 'comp-wavecv');
  waveBox.append(waveCv);

  // График кривой компрессии (Transfer)
  const graphBox = mkBox('graphbox', 'Compression');
  const cv = el('canvas', 'lspcomp-cv');
  graphBox.append(cv);

  const mGr = mkMeter('GR', '#3da5e0');
  const mSc = mkMeter('SC', '#d98a3f');
  const mOut = mkMeter('OUT', '#e25353');

  top.append(mIn.box, thrBox, waveBox, graphBox, mGr.box, mSc.box, mOut.box);
  card.append(top);

  /* ---------- THRESHOLD fader ---------- */
  const thrRng = { min: prm(P.THR).min ?? -60, max: prm(P.THR).max ?? 24 };
  let thrValue = v(P.THR);

  const layoutThr = () => {
    const H = thrFader.clientHeight || 200, pad = 12;
    const usable = Math.max(1, H - 2 * pad);
    const frac = fracOfDb(thrValue);        // та же шкала, что у графика Compression
    const y = pad + (1 - frac) * usable;
    const capH = Math.max(18, Math.min(40, H * 0.16));
    thrCap.style.width = capH + 'px';
    thrCap.style.height = capH + 'px';
    thrCap.style.top = (y - capH / 2) + 'px';
    thrFill.style.top = (y + capH / 2 - 2) + 'px';
    thrFill.style.bottom = (pad - 2) + 'px';
    thrVal.textContent = `${thrValue.toFixed(1)} dB`;
  };
  const setThrDom = (val) => {
    thrValue = Math.max(thrRng.min, Math.min(thrRng.max, val));
    layoutThr();
  };
  // пересчёт позиции при изменении размера (ResizeObserver)
  try {
    const ro = new ResizeObserver(() => layoutThr());
    ro.observe(thrFader);
    card._compRo = ro;
  } catch { /* ignore */ }
  setThrDom(thrValue);
  queueMicrotask(layoutThr);
  {
    let drag = null;
    const fromY = (clientY) => {
      const r = thrFader.getBoundingClientRect();
      const pad = 12, usable = Math.max(1, r.height - 2 * pad);
      const frac = 1 - clamp01((clientY - r.top - pad) / usable);   // 0 снизу .. 1 сверху
      return Math.max(thrRng.min, Math.min(thrRng.max, dbOfFrac(frac)));
    };
    const move = (e) => {
      if (!drag || e.pointerId !== drag) return;
      const val = fromY(e.clientY);
      setThrDom(val); setP(P.THR, val); drawTransfer();
    };
    const up = (e) => { if (e.pointerId === drag) drag = null; };
    thrFader.addEventListener('pointerdown', (e) => {
      e.preventDefault(); e.stopPropagation();
      drag = e.pointerId;
      try { thrFader.setPointerCapture(e.pointerId); } catch { /* ignore */ }
      const val = fromY(e.clientY);
      setThrDom(val); setP(P.THR, val); drawTransfer();
    });
    thrFader.addEventListener('pointermove', move);
    thrFader.addEventListener('pointerup', up);
    thrFader.addEventListener('pointercancel', up);
  }

  /* ---------- нижняя зона: Sidechain → Compressor → Dry/Wet ---------- */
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
      onChange: (x) => { setP(opt.id, x); drawTransfer(); },
    });
    body.append(kn);
    return kn;
  };

  /* ----- Sidechain: ключ (OFF/SELF/канал) + тип фильтра + Freq/Q/Gain ----- */
  const scState = {
    enabled: !!sc?.enabled,
    source: Number.isFinite(sc?.source) ? sc.source : -1,
    key_mode: Number.isFinite(sc?.key_mode) ? sc.key_mode : 0,
    key_freq: Number.isFinite(sc?.key_freq) ? sc.key_freq : 1000,
    key_q: Number.isFinite(sc?.key_q) ? sc.key_q : 0.7,
    gain_db: Number.isFinite(sc?.gain_db) ? sc.gain_db : 0,
  };
  const pushSc = () => {
    if (!onSidechain) return;
    onSidechain({
      kind, ch, slot: slotIdx,
      enabled: scState.enabled,
      source: scState.enabled ? scState.source : -1,
      key_mode: scState.key_mode,
      key_freq: scState.key_freq,
      key_q: scState.key_q,
      gain_db: scState.gain_db,
    });
  };

  const secSc = mkSect('Sidechain');
  {
    const selWrap = el('div', 'comp-sc-selects');
    const mkField = (label, node) => {
      const f = el('label', 'comp-sc-field');
      f.append(el('span', 'comp-sc-lbl', label), node);
      return f;
    };

    const srcSel = el('select', 'comp-sc-select');
    { const o = el('option', null, 'OFF'); o.value = 'off'; srcSel.appendChild(o); }
    { const o = el('option', null, 'SELF (own signal)'); o.value = 'self'; srcSel.appendChild(o); }
    (scSources || []).forEach((s) => {
      if (s.id === ch) return;
      const o = el('option', null, s.name || (kind === 'bus' ? `BUS ${s.id + 1}` : `CH ${s.id + 1}`));
      o.value = String(s.id);
      srcSel.appendChild(o);
    });
    srcSel.value = !scState.enabled ? 'off' : (scState.source < 0 ? 'self' : String(scState.source));
    if (!srcSel.value) srcSel.value = 'self';
    selWrap.append(mkField('Key', srcSel));

    const modeSel = el('select', 'comp-sc-select');
    [['Wideband', 0], ['Band-pass', 1], ['Low-pass', 2], ['High-pass', 3]]
      .forEach(([n, idv]) => {
        const o = el('option', null, n); o.value = String(idv);
        if (idv === scState.key_mode) o.selected = true;
        modeSel.appendChild(o);
      });
    selWrap.append(mkField('Key filter', modeSel));
    secSc.body.append(selWrap);

    const knobsWrap = el('div', 'comp-sc-knobs');
    const freqKn = makeKnob({
      min: 20, max: 20000, value: scState.key_freq, log: true,
      label: 'Freq', unit: 'Hz', size: KNOB_SIZE,
      onChange: (x) => { scState.key_freq = x; if (scState.enabled) pushSc(); },
    });
    const qKn = makeKnob({
      min: 0.1, max: 10, value: scState.key_q, log: true,
      label: 'Q', unit: '', size: KNOB_SIZE,
      onChange: (x) => { scState.key_q = x; if (scState.enabled) pushSc(); },
    });
    const gainKn = makeKnob({
      min: -60, max: 24, value: scState.gain_db,
      label: 'Key gain', unit: 'dB', size: KNOB_SIZE,
      onChange: (x) => { scState.gain_db = x; if (scState.enabled) pushSc(); },
    });
    knobsWrap.append(freqKn, qKn, gainKn);
    secSc.body.append(knobsWrap);

    const setFilterEnabled = () => {
      const dis = !(scState.enabled && scState.key_mode !== 0);
      for (const k of [freqKn, qKn]) {
        k.style.opacity = dis ? '0.35' : '1';
        k.style.pointerEvents = dis ? 'none' : '';
      }
    };
    setFilterEnabled();

    srcSel.addEventListener('change', () => {
      const val = srcSel.value;
      if (val === 'off') { scState.enabled = false; scState.source = -1; }
      else if (val === 'self') { scState.enabled = true; scState.source = -1; }
      else { scState.enabled = true; scState.source = Number(val); }
      pushSc();
      setFilterEnabled();
    });
    modeSel.addEventListener('change', () => {
      scState.key_mode = Number(modeSel.value);
      setFilterEnabled();
      pushSc();
    });
  }

  /* ----- Compressor ----- */
  const secComp = mkSect('Compressor');
  addKnob(secComp.body, { id: P.RATIO, label: 'Ratio' });
  addKnob(secComp.body, { id: P.KNEE, label: 'Knee', unit: 'dB' });
  const makeupKn = addKnob(secComp.body, { id: P.MAKEUP, label: 'Makeup', unit: 'dB' });
  addKnob(secComp.body, { id: P.ATK, label: 'Attack', unit: 'ms' });
  addKnob(secComp.body, { id: P.REL, label: 'Release', unit: 'ms' });
  addKnob(secComp.body, { id: P.PRECOMP, label: 'Pre-comp', unit: 'ms' });
  // Ручка Makeup не работает при включённом Auto makeup — гасим её.
  const setMakeupEnabled = () => {
    const dis = Math.round(v(P.AUTO_MK)) !== 0;
    makeupKn.style.opacity = dis ? '0.35' : '1';
    makeupKn.style.pointerEvents = dis ? 'none' : '';
  };
  {
    const mkChk = (id, label, after) => {
      const f = el('div', 'lspcomp-field');
      f.append(el('div', 'lspcomp-flbl', label));
      const btn = el('button', 'slot-bypass' + (Math.round(v(id)) ? ' on' : ''), Math.round(v(id)) ? 'ON' : 'OFF');
      btn.addEventListener('click', () => {
        const nv = Math.round(v(id)) ? 0 : 1;
        setP(id, nv);
        btn.textContent = nv ? 'ON' : 'OFF';
        btn.classList.toggle('on', !!nv);
        after && after(nv);
      });
      f.append(btn);
      return f;
    };
    secComp.body.append(mkChk(P.AUTO_MK, 'Auto makeup', setMakeupEnabled),
                        mkChk(P.AUTO_REL, 'Auto release'));
  }
  setMakeupEnabled();

  /* ----- Detector (pre-filter + RMS) + Legacy + Limiter ----- */
  const secDet = mkSect('Detector');
  addKnob(secDet.body, { id: P.RMS, label: 'RMS', unit: 'ms' });
  addKnob(secDet.body, { id: P.LP, label: 'Lowpass', unit: 'Hz' });
  addKnob(secDet.body, { id: P.HP, label: 'Hipass', unit: 'Hz' });
  {
    const mkChk = (id, label) => {
      const f = el('div', 'lspcomp-field');
      f.append(el('div', 'lspcomp-flbl', label));
      const btn = el('button', 'slot-bypass' + (Math.round(v(id)) ? ' on' : ''), Math.round(v(id)) ? 'ON' : 'OFF');
      btn.addEventListener('click', () => {
        const nv = Math.round(v(id)) ? 0 : 1;
        setP(id, nv);
        btn.textContent = nv ? 'ON' : 'OFF';
        btn.classList.toggle('on', !!nv);
      });
      f.append(btn);
      return f;
    };
    // Legacy — ветка knee: < 0.25 — A (weird), иначе B (classic).
    const f = el('div', 'lspcomp-field');
    f.append(el('div', 'lspcomp-flbl', 'Knee type'));
    const leg = el('button', 'slot-bypass' + ((v(P.LEGACY) || 0) < 0.25 ? ' on' : ''),
      (v(P.LEGACY) || 0) < 0.25 ? 'WEIRD' : 'CLASSIC');
    leg.addEventListener('click', () => {
      const nv = (v(P.LEGACY) || 0) < 0.25 ? 0.5 : 0.25;
      setP(P.LEGACY, nv);
      leg.textContent = nv < 0.25 ? 'WEIRD' : 'CLASSIC';
      leg.classList.toggle('on', nv < 0.25);
      drawTransfer();
    });
    f.append(leg);
    secDet.body.append(f, mkChk(P.LIMITER, 'Limiter'));
  }

  /* ----- Dry / Wet: только усиления ветвей в дБ -----
     Движок: out = in·dryLin + in·gain·wetLin.
       Wet = 0 dB, Dry = -80 dB — только сжатый сигнал (обычная компрессия).
       Dry = 0 dB, Wet = 0 dB — параллельная смесь 1:1.
       Dry = 0 dB, Wet = -80 dB — только сухой (без компрессии). */
  const secMix = mkSect('Dry/Wet');
  addKnob(secMix.body, { id: P.DRY, label: 'Dry', unit: 'dB' });
  addKnob(secMix.body, { id: P.WET, label: 'Wet', unit: 'dB' });

  lower.append(secSc.s, secComp.s, secDet.s, secMix.s);
  card.append(lower);

  /* ---------- бегущая волна (4 полосы in/sc/gr/out из capture) ---------- */
  const WB = 512;   // бинов истории на канал (capture 4×WB)
  let wave = [];   // capture 4×512
  let visIn = -120;

  /* ---------- график Transfer (квадратная сетка 8×8 по 12 дБ) ---------- */
  const drawTransfer = () => {
    const { w, h, ctx } = canvasDpr(cv);
    ctx.clearRect(0, 0, w, h);
    ctx.fillStyle = '#232830'; ctx.fillRect(0, 0, w, h);

    const N = CELLS, HI = 24;
    const l = 34, r = 10, t = 10, b = 22;
    const availW = w - l - r, availH = h - t - b;
    const cell = Math.min(availW / N, availH / N);
    const S = cell * N;
    const x0 = l + (availW - S) / 2, y0 = t + (availH - S) / 2;

    const pos = d => (d == null) ? 0 : Math.min(N, Math.max(0, 1 + (d + 60) / CELL_DB));
    const X = d => x0 + pos(d) * cell;
    const Y = d => y0 + S - pos(d) * cell;

    ctx.strokeStyle = '#2c333e'; ctx.lineWidth = 1;
    for (let i = 0; i <= N; i++) {
      const x = x0 + i * cell, y = y0 + i * cell;
      ctx.beginPath(); ctx.moveTo(x, y0); ctx.lineTo(x, y0 + S); ctx.stroke();
      ctx.beginPath(); ctx.moveTo(x0, y); ctx.lineTo(x0 + S, y); ctx.stroke();
    }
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

    // кривая компрессии: knee от thr до thr*kneeLin, 2 ветки по legacy
    const thr = thrValue, ratio = Math.max(1, v(P.RATIO));
    const kneeDb = Math.max(0, v(P.KNEE));
    const legacy = Number.isFinite(v(P.LEGACY)) ? v(P.LEGACY) : 0.25;
    const slope = ratio > 1 ? 1 - 1 / ratio : 0;
    ctx.strokeStyle = '#1fb6d9'; ctx.lineWidth = 2.2; ctx.beginPath();
    const kneeLin = Math.pow(10, kneeDb / 20);
    const kCap = Math.min(kneeLin, 16);
    const compOut = (d) => {
      const x = Math.pow(10, d / 20), T = Math.pow(10, thr / 20);
      if (x <= T) return d;
      const kTop = T * kneeLin;
      let g;
      if (x >= kTop) g = Math.exp(-slope * Math.log(x / T));
      else {
        const t = (x - T) / (kTop - T);
        g = (legacy % 0.5) < 0.25 ? Math.pow(kCap, -t * slope)
          : Math.pow(1 + t * (kCap - 1), -slope);
      }
      return d + 20 * Math.log10(Math.max(g, 1e-9));
    };
    for (let d = -60; d <= HI; d += 0.5) {
      const out = Math.max(-60, Math.min(HI, compOut(d)));
      const px = X(d), py = Y(out);
      d === -60 ? ctx.moveTo(px, py) : ctx.lineTo(px, py);
    }
    ctx.stroke();

    // порог (вертикальная линия)
    if (thr >= -60 && thr <= HI) {
      ctx.save(); ctx.setLineDash([4, 3]); ctx.strokeStyle = '#ffd54f'; ctx.lineWidth = 1; ctx.beginPath();
      ctx.moveTo(X(thr), y0); ctx.lineTo(X(thr), y0 + S); ctx.stroke(); ctx.restore();
    }

    // точка входа/выхода (in → out)
    if (visIn > -100) {
      const px = X(visIn), py = Y(Math.max(-60, Math.min(HI, compOut(visIn))));
      ctx.beginPath(); ctx.arc(px, py, 3.5, 0, 7);
      ctx.fillStyle = '#ffd54f'; ctx.fill();
    }
  };

  /* ---------- пики сигнала (in/out/gr/sc) ----------
     Положительная полуволна (IN бледный, ярче OUT, SC) — от НИЖНЕГО края
     дорожки вверх; отрицательная (GR) — от ВЕРХНЕГО края вниз.
     Окно — 512 бинов (широкое). */
  const drawWave = () => {
    const { w, h, ctx } = canvasDpr(waveCv);
    ctx.clearRect(0, 0, w, h);
    ctx.fillStyle = '#0b0e13'; ctx.fillRect(0, 0, w, h);
    const rows = [
      { name: 'GR', col: '#3da5e0', data: wave.slice(2 * WB, 3 * WB), isDb: true,  down: true },
      { name: 'IN', col: '#e25353', data: wave.slice(0, WB),          isDb: false, inAlpha: 0.35,
        out: wave.slice(3 * WB, 4 * WB), outCol: '#ff5252', outAlpha: 1.0 },
      { name: 'SC', col: '#d98a3f', data: wave.slice(WB, 2 * WB),     isDb: false, inAlpha: 0.85 },
    ];
    const weights = [0.8, 1.6, 0.8];
    const totalW = weights.reduce((a, b) => a + b, 0);
    let yTop = 0;
    rows.forEach((row, idx) => {
      const rh = h * weights[idx] / totalW;
      const y0 = yTop, yBot = y0 + rh;
      yTop = yBot;
      ctx.strokeStyle = '#1c222b'; ctx.lineWidth = 1;
      ctx.strokeRect(0.5, y0 + 0.5, w - 1, rh - 1);
      ctx.fillStyle = '#8b909a'; ctx.font = '9px monospace';
      ctx.textAlign = 'left'; ctx.textBaseline = 'top';
      ctx.fillText(row.name, 4, y0 + 2);
      const N = row.data.length;
      if (!N) return;
      const amp = rh - 1.5;
      const toFrac = (val) => {
        if (row.isDb) return clamp01(val / 24);
        return fracOfDb(val > 1e-6 ? 20 * Math.log10(val) : -120);
      };
      const bw = Math.max(1, (w - 8) / N);
      const drawPeaks = (data, col, alpha) => {
        ctx.fillStyle = col; ctx.globalAlpha = alpha;
        for (let i = 0; i < N; i++) {
          const f = toFrac(data[i] || 0);
          if (f <= 0.004) continue;
          const px = 4 + (w - 8) * i / N;
          const ph = f * amp;
          // положительная — от нижнего края вверх; GR (down) — от верхнего вниз.
          const y = row.down ? y0 + 1 : yBot - 1 - ph;
          ctx.fillRect(px, y, Math.max(1, bw - 0.5), ph);
        }
        ctx.globalAlpha = 1;
      };
      if (row.out) {
        drawPeaks(row.data, row.col, row.inAlpha ?? 0.45);        // вход — бледный
        drawPeaks(row.out, row.outCol || '#ff5252', row.outAlpha ?? 0.95);  // сжатый — ярче
      } else {
        drawPeaks(row.data, row.col, row.inAlpha ?? 0.9);
      }
    });
  };

  /* ---------- метры (полосы-сегменты) ---------- */
  const mkBars = (m) => {
    m.bar.innerHTML = '';
    const n = 40;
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

  /* ---------- опрос метрик/capture ----------
     Один такт: метры + пики (capture) вместе, с той же частотой
     (meterPollMs = 1000/meterHz, по умолчанию 20 Гц, как метры в шапке). */
  let alive = true, tTick = 0, wasConnected = false;
  // Шкала у всех метров одна (как у графика): -inf..+24 (8 ячеек по 12 дБ).
  const meterFrac = (db) => fracOfDb(db);
  const grFrac = (db) => clamp01(Math.abs(db) / 24);      // GR — величина 0..24 дБ

  const tick = async () => {
    if (!alive) return;
    if (card.isConnected) wasConnected = true;
    else if (wasConnected) { alive = false; return; }
    // Метры и пики — параллельно, в одном такте (один кадр как у метрок).
    const [rm, rc] = await Promise.all([
      api.slotMeters(kind, ch, slotIdx).catch(() => null),
      api.slotCapture(kind, ch, slotIdx, 4 * WB).catch(() => null),
    ]);
    try {
      if (rm) {
        const m = rm.meters || [];
        // meters: [gr, env, in, sc, out]
        const gr  = typeof m[0] === 'number' ? m[0] : 0;
        const env = typeof m[1] === 'number' ? m[1] : -120;
        const inL = typeof m[2] === 'number' ? m[2] : env;
        const scL = typeof m[3] === 'number' ? m[3] : -120;
        const outL= typeof m[4] === 'number' ? m[4] : env;
        mGr.val.textContent = gr.toFixed(1); mGr.val.classList.add('neg');
        mSc.val.textContent = fmtDb(scL);
        mIn.val.textContent = fmtDb(inL);
        mOut.val.textContent = fmtDb(outL);
        setBars(barsGr, grFrac(gr), '#3da5e0');
        setBars(barsSc, meterFrac(scL), '#d98a3f');
        setBars(barsIn, meterFrac(inL), '#e25353');
        setBars(barsOut, meterFrac(outL), '#e25353');
        visIn = inL;
        drawTransfer();
      }
      if (rc && Array.isArray(rc.data) && rc.data.length >= 4 * WB) {
        wave = rc.data.slice(0, 4 * WB);
        drawWave();
      }
    } catch { /* ignore */ }
    if (alive) tTick = setTimeout(tick, meterPollMs());
  };

  drawTransfer();
  drawWave();
  tTick = setTimeout(tick, 30);

  const origRemove = card.remove.bind(card);
  card.remove = () => {
    alive = false; clearTimeout(tTick);
    try { card._compRo?.disconnect(); } catch { /* ignore */ }
    origRemove();
  };
  return card;
}
