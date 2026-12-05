/* ==========================================================================
   MIX.G — UI нативного EQ8 (как в livemixer).

   График АЧХ (лог 20 Гц…20 кГц, ±30 дБ), спектр pre/post, 8 полос + 9-я
   динамическая (полоса с гейтом). Панель выбранной полосы: тип, порядок,
   Freq/Gain/Q, у динамики — параметры динамики и источник ключа.

   Работает на УНИВЕРСАЛЬНОМ протоколе слота (как CLAP):
     params: [{index,id,name,min,max,def,value,log,unit}]
     setParam(index, value) → /api/slot/param
     meters: [grDb]  → /api/slot/meters
   ========================================================================== */

import { api } from './api-client.js';
import { el, makeKnob, startSlotMeters, startSpectrum, canvasDpr } from './native-controls.js';

// id полей полосы (совпадают с EQ8.h eq8param)
const B = { FREQ: 0, GAIN: 1, Q: 2, TYPE: 3, ENABLED: 4, ORDER: 5 };
const STRIDE = 6, NBANDS = 8, DYN = 48;
// Поля динамики (id 48..58)
const D = { FREQ: 0, GAIN: 1, Q: 2, ENABLED: 3, THR: 4, RATIO: 5, ATK: 6, REL: 7,
            RANGE: 8, MODE: 9, HOLD: 10, TYPE: 11 };

const TYPES = [
  [0, 'Peak'], [1, 'Low Shelf'], [2, 'High Shelf'],
  [3, 'Low Cut'], [4, 'High Cut'], [5, 'Notch'], [6, 'All Pass']
];
// Тип динамической полосы (совпадает с EQ8.h DynType / dynLspType).
const DYN_TYPES = [
  [0, 'Bell'], [1, 'Low Shelf'], [2, 'High Shelf'],
  [3, 'Low Cut'], [4, 'High Cut'], [5, 'Notch']
];
const TYPE_NAME = Object.fromEntries(TYPES);
const F = { fMin: 20, fMax: 20000, dbMin: -30, dbMax: 30 };

/* ---------- Коэффициенты и АЧХ (те же RBJ, что в DSP) ---------- */
function bandCoeffs(type, sr, freq, gainDb, q) {
  const PI = Math.PI;
  freq = Math.max(10, Math.min(freq, sr * 0.49));
  q = Math.max(0.05, q);
  const A = Math.pow(10, gainDb / 40);
  const w0 = 2 * PI * freq / sr, cw = Math.cos(w0), sw = Math.sin(w0);
  const alpha = sw / (2 * q);
  let b0, b1, b2, a0, a1, a2;
  switch (type) {
    case 1: { const sq = 2 * Math.sqrt(A) * alpha;
      a0 = (A+1)+(A-1)*cw+sq; a1 = -2*((A-1)+(A+1)*cw); a2 = (A+1)+(A-1)*cw-sq;
      b0 = A*((A+1)-(A-1)*cw+sq); b1 = 2*A*((A-1)-(A+1)*cw); b2 = A*((A+1)-(A-1)*cw-sq); } break;
    case 2: { const sq = 2 * Math.sqrt(A) * alpha;
      a0 = (A+1)-(A-1)*cw+sq; a1 = 2*((A-1)-(A+1)*cw); a2 = (A+1)-(A-1)*cw-sq;
      b0 = A*((A+1)+(A-1)*cw+sq); b1 = -2*A*((A-1)+(A+1)*cw); b2 = A*((A+1)+(A-1)*cw-sq); } break;
    case 3: a0 = 1+alpha; a1 = -2*cw; a2 = 1-alpha; b0 = (1+cw)*0.5; b1 = -(1+cw); b2 = (1+cw)*0.5; break;
    case 4: a0 = 1+alpha; a1 = -2*cw; a2 = 1-alpha; b0 = (1-cw)*0.5; b1 = 1-cw; b2 = (1-cw)*0.5; break;
    case 5: a0 = 1+alpha; a1 = -2*cw; a2 = 1-alpha; b0 = 1; b1 = -2*cw; b2 = 1; break;
    case 6: a0 = 1+alpha; a1 = -2*cw; a2 = 1-alpha; b0 = 1-alpha; b1 = -2*cw; b2 = 1+alpha; break;
    default: a0 = 1+alpha/A; a1 = -2*cw; a2 = 1-alpha/A; b0 = 1+alpha*A; b1 = -2*cw; b2 = 1-alpha*A;
  }
  return { b0: b0/a0, b1: b1/a0, b2: b2/a0, a1: a1/a0, a2: a2/a0 };
}
function firstOrder(type, sr, freq) {
  const PI = Math.PI;
  freq = Math.max(10, Math.min(freq, sr * 0.49));
  const w0 = 2 * PI * freq / sr, K = Math.sin(w0) / (1 + Math.cos(w0));
  const a0 = 1 + K;
  if (type === 3) return { b0: 1/a0, b1: -1/a0, b2: 0, a1: (K-1)/a0, a2: 0 };
  return { b0: K/a0, b1: K/a0, b2: 0, a1: (K-1)/a0, a2: 0 };
}
function magDb(c, sr, f) {
  const w = 2 * Math.PI * f / sr, cw = Math.cos(w), sw = Math.sin(w);
  const c2 = Math.cos(2*w), s2 = Math.sin(2*w);
  const nr = c.b0 + c.b1*cw + c.b2*c2, ni = c.b1*sw + c.b2*s2;
  const dr = 1 + c.a1*cw + c.a2*c2, di = c.a1*sw + c.a2*s2;
  return 20 * Math.log10((Math.hypot(nr, ni) + 1e-12) / (Math.hypot(dr, di) + 1e-12));
}

/**
 * Карточка EQ8.
 * @param {object} opts
 *   params: [{index,min,max,def,value,log,unit,name}]
 *   setParam(index, value), onBypass(on), bypass
 *   kind, ch, slotIdx — для метов
 *   host — элемент, по выходу из DOM останавливаем метры
 */
export function renderEq8({ params, setParam, onBypass, bypass, kind, ch, slotIdx, host }) {
  const v = (i) => params[i]?.value ?? 0;
  const prm = (i) => params[i] || { min: 0, max: 1, def: 0, value: 0 };
  const card = el('div', 'slot-card native eq8' + (bypass ? ' bypassed' : ''));

  // --- шапка ---
  const head = el('div', 'slot-head');
  head.append(el('span', 'slot-name', 'EQ8'), el('span', 'slot-tag', 'native'));
  const bypassBtn = el('button', 'slot-bypass' + (bypass ? ' on' : ''), 'BYPASS');
  bypassBtn.addEventListener('click', () => onBypass?.(!bypass));
  head.append(bypassBtn);
  card.append(head);

  // --- отправка параметра в движок ---
  //
  // Раньше setParam шёл через per-knob onChange напрямую. При
  // pointermove по графику (перетаскивание полосы) — 60…200 запросов/с
  // с «рваным» набором соседних значений; хост/движок не успевает, и
  // главное — движок на каждый запрос пишет значение в модель целиком.
  // Отсюда — эффект «ручка не отпускает», дергается.
  //
  // Делаем локальную шину: последнее значение на параметр + один
  // in-flight запрос. Пока он летит, остальные складываются в
  // next и отправляются по завершении (conflation-by-key), то есть в
  // секунду уходит не больше, чем выдерживает HTTP-цикл, а визуально
  // ручка остаётся плавной (params[i].value пишется сразу).
  const inflight = new Map();   // idx → Promise
  const pending  = new Map();   // idx → последнее ожидающее значение
  const coalesce = (idx, value) => {
    if (inflight.has(idx)) { pending.set(idx, value); return; }
    const fire = (v) => {
      const pr = Promise.resolve(setParam(idx, v)).catch(() => {}).finally(() => {
        inflight.delete(idx);
        if (pending.has(idx)) {
          const nv = pending.get(idx); pending.delete(idx);
          fire(nv);
        }
      });
      inflight.set(idx, pr);
    };
    fire(value);
  };

  // --- график ---
  const graphBox = el('div', 'eq-graph');
  const cv = el('canvas', 'eq-cv');
  graphBox.append(cv);
  card.append(graphBox);

  // --- панель полосы ---
  const panel = el('div', 'eq-panel');
  card.append(panel);

  let sel = 0;               // 0..7 или 'dyn'
  let grDb = 0;              // current GR динамической полосы
  let stopMeters = null;
  let stopRta = null;        // спектр мастер-выхода
  let rta = null;            // { db:[…], low, high } последний снимок

  // геометрия
  const geom = (w, h) => {
    const padL = 30, padB = 16, plotW = Math.max(10, w - padL), plotH = Math.max(10, h - padB);
    const lg = Math.log10(F.fMax / F.fMin);
    return {
      padL, padB, plotW, plotH,
      x: (f) => padL + (Math.log10(Math.max(F.fMin, f) / F.fMin) / lg) * plotW,
      y: (db) => padB + plotH - ((Math.max(F.dbMin, Math.min(F.dbMax, db)) - F.dbMin) / (F.dbMax - F.dbMin)) * plotH,
      fAt: (px) => F.fMin * Math.pow(F.fMax / F.fMin, (px - padL) / plotW),
      dbAt: (py) => F.dbMin + (padB + plotH - py) / plotH * (F.dbMax - F.dbMin),
    };
  };

  let pts = [];
  const redraw = () => {
    const { w, h, ctx } = canvasDpr(cv);
    ctx.clearRect(0, 0, w, h);
    ctx.fillStyle = '#0a0a0f'; ctx.fillRect(0, 0, w, h);
    const G = geom(w, h);
    const { padL, padB, plotW, plotH } = G;

    // сетка
    ctx.font = '10px sans-serif';
    const lblF = new Set([20,50,100,200,500,1000,2000,5000,10000,20000]);
    for (let dec = F.fMin; dec <= F.fMax; dec *= 10)
      for (let m = 1; m <= 9; ++m) {
        const f = dec * m; if (f < F.fMin || f > F.fMax) continue;
        const x = G.x(f); const major = (m === 1);
        ctx.strokeStyle = major ? '#2a2a36' : '#16161f';
        ctx.beginPath(); ctx.moveTo(x, padB); ctx.lineTo(x, padB + plotH); ctx.stroke();
        if (lblF.has(f)) { ctx.fillStyle = '#7b818c';
          ctx.fillText(f >= 1000 ? (f/1000)+'k' : String(f), x+1, h-3); }
      }
    for (const db of [-24, -12, 0, 12, 24]) {
      const y = G.y(db); ctx.strokeStyle = db === 0 ? '#3a3a48' : '#1e1e28';
      ctx.beginPath(); ctx.moveTo(padL, y); ctx.lineTo(w, y); ctx.stroke();
      ctx.fillStyle = '#5b606a'; ctx.fillText((db>0?'+':'')+db, 1, y-2);
    }
    ctx.strokeStyle = '#2a2a36'; ctx.strokeRect(padL+0.5, padB+0.5, plotW-1, plotH-1);

    // --- RTA (заливка под кривой) ---
    // Лог-сетка бинов совпадает с осью X (20 Гц…20 кГц). Шкала громкости
    // RTA — −120…+6 дБ: живой сигнал микрофона часто −60…−100 дБ, при
    // старом дне −90 дБ спектр уходил за край и был невидим.
    if (rta && rta.db && rta.db.length) {
      // Спектр приходит побиново (лог-сетка). Раньше рисовали по индексам
      // с равным шагом — это вытягивало НЧ (там бинов густо) и сжимало ВЧ.
      // Теперь по НАСТОЯЩЕЙ частоте каждого бина → совпадает с АЧХ и сеткой.
      const n = rta.db.length;
      const lo = rta.low_hz || F.fMin, hi = rta.high_hz || F.fMax;
      const lgLo = Math.log(lo), lgHi = Math.log(hi);
      const dbTop = 6, dbBot = -120;
      const yOf = (db) => padB + plotH * (1 - Math.max(0, Math.min(1, (db - dbBot) / (dbTop - dbBot))));
      ctx.beginPath();
      ctx.moveTo(padL, padB + plotH);
      for (let i = 0; i < n; ++i) {
        const fShown = Math.exp(lgLo + (i / (n - 1)) * (lgHi - lgLo));
        const x = G.x(fShown);
        ctx.lineTo(x, yOf(rta.db[i]));
      }
      ctx.lineTo(padL + plotW, padB + plotH);
      ctx.closePath();
      const gr = ctx.createLinearGradient(0, padB, 0, padB + plotH);
      gr.addColorStop(0, 'rgba(79,195,247,0.34)');
      gr.addColorStop(1, 'rgba(79,195,247,0.02)');
      ctx.fillStyle = gr; ctx.fill();
      ctx.strokeStyle = 'rgba(79,195,247,0.75)'; ctx.lineWidth = 1; ctx.stroke();
    }

    const SR = 48000;
    // АЧХ 8 полос
    const coefs = [];
    for (let b = 0; b < NBANDS; ++b) {
      const base = b * STRIDE;
      if (v(base + B.ENABLED) !== 0) {
        const ty = v(base + B.TYPE)|0, f = v(base + B.FREQ) || 1000,
              g = v(base + B.GAIN) || 0, q = v(base + B.Q) || 0.7;
        coefs.push(bandCoeffs(ty, SR, f, g, q));
        const ord = v(base + B.ORDER)|0;
        if (ord === 1) coefs.push(firstOrder(ty, SR, f));
        else if (ord >= 2) coefs.push(bandCoeffs(ty, SR, f, g, 0.5412));
      }
    }
    ctx.beginPath();
    for (let px = 0; px <= plotW; px += 1) {
      const f = F.fMin * Math.pow(F.fMax / F.fMin, px / plotW);
      let db = 0; for (const c of coefs) db += magDb(c, SR, f);
      const y = G.y(db);
      px === 0 ? ctx.moveTo(padL+px, y) : ctx.lineTo(padL+px, y);
    }
    ctx.strokeStyle = '#00ff66'; ctx.lineWidth = 2; ctx.stroke();

    // динамическая полоса (пунктир, жёлтая) + текущий GR
    const dOn = v(DYN + D.ENABLED) !== 0;
    if (dOn) {
      const df = v(DYN + D.FREQ) || 2000, dg = v(DYN + D.GAIN) || 0, dq = v(DYN + D.Q) || 1;
      // Тип динамической полосы: bell / shelf / HP / LP / notch.
      // В UI-типах индексы совпадают: 0=bell,1=LS,2=HS,3=HP,4=LP,5=notch,
      // а в bandCoeffs это 0,1,2,3,4,5 — передаём как есть.
      const dty = v(DYN + D.TYPE)|0;
      const dc = bandCoeffs(dty, SR, df, dg, dq);
      ctx.beginPath();
      for (let px = 0; px <= plotW; px += 1) {
        const f = F.fMin * Math.pow(F.fMax / F.fMin, px / plotW);
        const y = G.y(magDb(dc, SR, f));
        px === 0 ? ctx.moveTo(padL+px, y) : ctx.lineTo(padL+px, y);
      }
      ctx.strokeStyle = 'rgba(255,213,79,0.9)'; ctx.lineWidth = 1.5;
      ctx.setLineDash([5, 4]); ctx.stroke(); ctx.setLineDash([]);
    }

    // точки полос
    pts = [];
    for (let b = 0; b < NBANDS; ++b) {
      const base = b * STRIDE;
      const on = v(base + B.ENABLED) !== 0;
      const ty = v(base + B.TYPE)|0, f = v(base + B.FREQ) || 1000,
            g = v(base + B.GAIN) || 0;
      const emDb = (ty === 1 || ty === 2) ? g * 0.5 : (ty >= 3 ? 0 : g);
      const px = G.x(f), py = G.y(emDb);
      pts.push({ kind: 'band', b, x: px, y: py, on, f, ty });
      const isSel = sel === b;
      ctx.beginPath(); ctx.arc(px, py, isSel ? 9 : 7, 0, 7);
      ctx.fillStyle = on ? (isSel ? '#00ff66' : '#0e3d22') : '#2a2d34'; ctx.fill();
      ctx.lineWidth = isSel ? 2.5 : 1.5;
      ctx.strokeStyle = on ? '#00ff66' : '#4a4f58'; ctx.stroke();
      ctx.font = 'bold 11px sans-serif'; ctx.textAlign = 'center'; ctx.textBaseline = 'middle';
      ctx.fillStyle = on ? (isSel ? '#000' : '#9fe8bf') : '#6b7078';
      ctx.fillText(String(b + 1), px, py + 0.5);
    }
    // динамическая точка «D»
    {
      const on = v(DYN + D.ENABLED) !== 0;
      const f = v(DYN + D.FREQ) || 2000, g = v(DYN + D.GAIN) || 0;
      const px = G.x(f), py = G.y(g);
      pts.push({ kind: 'dyn', x: px, y: py, f, g });
      const isSel = sel === 'dyn';
      ctx.beginPath(); ctx.arc(px, py, isSel ? 10 : 8, 0, 7);
      ctx.fillStyle = on ? (isSel ? '#ffd54f' : '#4a3d10') : '#2a2d34'; ctx.fill();
      ctx.lineWidth = isSel ? 2.5 : 1.5; ctx.setLineDash([3, 2]);
      ctx.strokeStyle = on ? '#ffd54f' : '#4a4f58'; ctx.stroke(); ctx.setLineDash([]);
      ctx.font = 'bold 11px sans-serif'; ctx.textAlign = 'center'; ctx.textBaseline = 'middle';
      ctx.fillStyle = on ? (isSel ? '#000' : '#ffe9a3') : '#6b7078';
      ctx.fillText('D', px, py + 0.5);
    }
    ctx.textAlign = 'start'; ctx.textBaseline = 'alphabetic';
  };

  // --- панель выбранной полосы ---
  const knobBox = el('div', 'eq-knobs');
  const renderPanel = () => {
    panel.innerHTML = '';
    const isDyn = sel === 'dyn';
    const base = isDyn ? DYN : sel * STRIDE;

    const top = el('div', 'eq-panel-top');
    // ON
    const on = el('label', 'eq-chk');
    const onCb = el('input'); onCb.type = 'checkbox';
    onCb.checked = v(base + (isDyn ? D.ENABLED : B.ENABLED)) !== 0;
    onCb.addEventListener('change', () => { coalesce(base + (isDyn ? D.ENABLED : B.ENABLED), onCb.checked ? 1 : 0); params[base + (isDyn ? D.ENABLED : B.ENABLED)].value = onCb.checked ? 1 : 0; redraw(); });
    on.append(onCb, document.createTextNode('ON')); top.append(on);

    // Тип
    top.append(el('span', 'eq-lbl', 'Тип'));
    if (isDyn) {
      // У динамической полосы свой набор (bell/shelf/HP/LP/notch) —
      // это параметр 59, переключает FILTER-каскад внутри LSP DynBand.
      const dtySel = el('select', 'eq-select');
      for (const [t, n] of DYN_TYPES) {
        const o = el('option', null, n); o.value = String(t); dtySel.appendChild(o);
      }
      dtySel.value = String(v(DYN + D.TYPE)|0);
      dtySel.addEventListener('change', () => {
        coalesce(DYN + D.TYPE, Number(dtySel.value));
        params[DYN + D.TYPE].value = Number(dtySel.value);
        redraw();
      });
      top.append(dtySel);
    }
    const tySel = el('select', 'eq-select');
    for (const [t, n] of TYPES) { const o = el('option', null, n); o.value = String(t); tySel.appendChild(o); }
    const tyVal = v(base + B.TYPE)|0;
    tySel.value = String(tyVal);
    tySel.disabled = isDyn;
    if (!isDyn) top.append(tySel);
    tySel.addEventListener('change', () => { coalesce(base + B.TYPE, Number(tySel.value)); params[base + B.TYPE].value = Number(tySel.value); renderPanel(); redraw(); });

    // Порядок (только cut)
    if (!isDyn && (tyVal === 3 || tyVal === 4)) {
      top.append(el('span', 'eq-lbl', 'Порядок'));
      const ordSel = el('select', 'eq-select');
      [[0,'12 dB/oct'],[1,'18 dB/oct'],[2,'24 dB/oct']].forEach(([o, n]) => {
        const op = el('option', null, n); op.value = String(o); ordSel.appendChild(op); });
      ordSel.value = String(v(base + B.ORDER)|0);
      ordSel.addEventListener('change', () => { coalesce(base + B.ORDER, Number(ordSel.value)); params[base + B.ORDER].value = Number(ordSel.value); redraw(); });
      top.append(ordSel);
    }
    panel.append(top);

    // Кнобы Freq/Gain/Q
    knobBox.innerHTML = '';
    const mk = (idx, label, opts, noGain) => {
      const p = prm(idx);
      const k = makeKnob({
        min: p.min, max: p.max, value: v(idx), label, unit: p.unit || '',
        log: !!p.log, size: 56,
        onChange: (x) => { coalesce(idx, x); params[idx].value = x; redraw(); }
      });
      if (noGain) { k.style.opacity = '0.35'; k.style.pointerEvents = 'none'; }
      knobBox.appendChild(k);
      return k;
    };
    mk(base + (isDyn ? D.FREQ : B.FREQ), 'Freq', {}, false);
    mk(base + (isDyn ? D.GAIN : B.GAIN), 'Gain', {}, false);
    mk(base + (isDyn ? D.Q : B.Q), 'Q', {}, false);

    if (isDyn) {
      // динамика
      const dyn = el('div', 'eq-dyn');
      [['Thr', D.THR], ['Ratio', D.RATIO], ['Atk', D.ATK], ['Rel', D.REL],
       ['Range', D.RANGE], ['Hold', D.HOLD]].forEach(([lbl, fld]) => {
        dyn.appendChild(mk(DYN + fld, lbl, {}, false));
      });
      panel.append(dyn);
    }
    panel.append(knobBox);
  };

  // --- жесты на графике: выбор/перетаскивание точки ---
  let drag = null;
  const onMove = (e) => {
    if (!drag) return;
    const r = cv.getBoundingClientRect();
    const px = e.clientX - r.left, py = e.clientY - r.top;
    const G = geom(cv.clientWidth, cv.clientHeight);
    const f = Math.max(F.fMin, Math.min(F.fMax, G.fAt(px)));
    const isDyn = sel === 'dyn';
    const base = isDyn ? DYN : sel * STRIDE;
    const fld = isDyn ? [D.FREQ, D.GAIN] : [B.FREQ, B.GAIN];
    coalesce(base + fld[0], Math.round(f));
    params[base + fld[0]].value = Math.round(f);
    if (!isDyn) {
      const ty = v(base + B.TYPE)|0;
      if (ty === 0) {   // Peak — двигаем и усиление
        const db = Math.max(F.dbMin, Math.min(F.dbMax, G.dbAt(py)));
        coalesce(base + B.GAIN, Math.round(db * 2) / 2);
        params[base + B.GAIN].value = Math.round(db * 2) / 2;
      }
    } else {
      const dg = Math.max(F.dbMin, Math.min(F.dbMax, G.dbAt(py)));
      coalesce(base + D.GAIN, Math.round(dg * 2) / 2);
      params[base + D.GAIN].value = Math.round(dg * 2) / 2;
    }
    redraw();
  };
  const onUp = () => {
    if (!drag) return; drag = null;
    window.removeEventListener('pointermove', onMove);
    window.removeEventListener('pointerup', onUp);
    window.removeEventListener('pointercancel', onUp);
    renderPanel();
  };
  cv.addEventListener('pointerdown', (e) => {
    if (e.button !== 0 && e.button !== undefined) return;
    const r = cv.getBoundingClientRect();
    const px = e.clientX - r.left, py = e.clientY - r.top;
    let hit = null;
    for (const p of pts) if (Math.hypot(p.x - px, p.y - py) < 12) { hit = p; break; }
    if (!hit) return;
    sel = hit.kind === 'dyn' ? 'dyn' : hit.b;
    drag = { p: hit };
    window.addEventListener('pointermove', onMove);
    window.addEventListener('pointerup', onUp);
    window.addEventListener('pointercancel', onUp);
    renderPanel(); redraw();
  });

  renderPanel();
  redraw();

  // живые метры → текущий GR динамической полосы (рисуем линию)
  stopMeters = startSlotMeters(kind, ch, slotIdx, host || card, (meters) => {
    const newGr = meters[0] ?? 0;
    if (Math.abs(newGr - grDb) > 0.05) { grDb = newGr; redraw(); }
  });

  // RTA — сигнал ПОСЛЕ этого эквалайзера (для канала/шины — тап слота).
  // У МАСТЕРА своего тапа нет: показываем мастер-выход (scope=master).
  const rtaTarget = (kind === 'master') ? null : { kind, ch, slot: slotIdx };
  stopRta = startSpectrum(host || card, (s) => { rta = s; redraw(); }, 66, rtaTarget);

  const origRemove = card.remove.bind(card);
  card.remove = () => {
    stopMeters && stopMeters();
    stopRta && stopRta();
    // Закрыли эквалайзер — снимаем тап (только для канала/шины).
    if (kind !== 'master') { try { api.spectrumTap(kind, -1, -1); } catch { /* движок выключен */ } }
    origRemove();
  };
  return card;
}
