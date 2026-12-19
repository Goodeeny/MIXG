/* ==========================================================================
   MIX.G — UI нативного LSP Parametric EQ x16 (тип "lspeq16").

   Панель в стиле MIX.G / EQ8 (для сенсорных экранов):
     * крупная панель АЧХ (log 20 Гц…20 кГц): кривая из движка (slot/plot, kind=0),
       поверх — точки полос (кликабельны), выделенная крупнее;
     * RTA вкл/выкл кнопкой над графиком;
     * полоса выбирается точкой на графике ИЛИ чипом в ленте 1…16;
     * для ВЫДЕЛЕННОЙ полосы показываются её регуляторы: тип (select),
       Freq/Gain/Q крупными кнобами внизу (в одну линию).

   Параметры: band*4 + [type, freq, gain, q]; тип 0=Off…7=Band-Pass (mapType).
   ========================================================================== */

import { el, makeKnob, canvasDpr, startSpectrum, engineSampleRate, primeSampleRate, KNOB_SIZE, rtaScale } from './native-controls.js';
import { api } from './api-client.js';
import { attachEqGestures } from './eq-gestures.js';
import { bandMagDb } from './eq-band-curves.js';

const BAND_TYPES = [
  'Off', 'Peak', 'Low Shelf', 'High Shelf', 'Low Cut', 'High Cut', 'Notch', 'Band Pass',
];
// Тип UI → тип для bandMagDb (eq-band-curves: 0 Peak,1 LShelf,2 HShelf,3 HP,4 LP,5 Notch,6 BP).
const UI_TO_CURVE = [null, 0, 1, 2, 3, 4, 5, 6];
// Палитра полос (как в Pro-Q/LSP): каждая полоса своим цветом.
const BAND_COLORS = ['#ff5d5d', '#ff9f43', '#ffd93b', '#7ed957', '#3ddc84', '#3ddcba',
  '#33c9ff', '#4f9bff', '#6f7dff', '#a86bff', '#d86bff', '#ff6bd0',
  '#ff6ba4', '#ff8a6b', '#c0a080', '#8b909a'];
const FIELD = { TYPE: 0, FREQ: 1, GAIN: 2, Q: 3 };
const BANDS = 16;
const DB_TOP = 24, DB_BOT = -24;

const f0 = 20, f1 = 20000;
function freqToX(f, w) { return (Math.log(Math.max(f0, f) / f0) / Math.log(f1 / f0)) * w; }
function xToFreq(px, w) { return f0 * Math.pow(f1 / f0, px / w); }

export function renderLspEq({ params, setParam, onBypass, bypass, kind, ch, slotIdx, type, label }) {
  const val = (i) => { const p = params[i]; return p && Number.isFinite(p.value) ? p.value : (p?.def ?? 0); };
  const idx = (b, f) => b * 4 + f;
  let plotKickTimer = 0, plotKickLast = 0;
  const kickPlot = () => {
    if (plotKickTimer) return;
    const wait = Math.max(0, 40 - (performance.now() - plotKickLast));
    plotKickTimer = setTimeout(() => { plotKickTimer = 0; plotKickLast = performance.now(); refreshPlotOnce(); }, wait);
  };
  const setP = (i, v) => {
    setParam(i, v);
    if (params[i]) params[i].value = v;
    const k = posKnobs.get(i); if (k && k.setValue) k.setValue(v);
    kickPlot();
  };

  const card = el('div', 'slot-card lsp-card lsp-eq' + (bypass ? ' bypassed' : ''));

  // ---- шапка ----
  const head = el('div', 'slot-head');
  head.append(el('span', 'lsp-brand', '◈ LSP'),
              el('span', 'slot-name', label || 'LSP Parametric EQ'),
              el('span', 'slot-tag', 'нативный'));
  const bypassBtn = el('button', 'slot-bypass' + (bypass ? ' on' : ''), 'BYPASS');
  bypassBtn.addEventListener('click', () => onBypass?.(!card.classList.contains('bypassed')));
  head.append(bypassBtn);
  card.append(head);

  // ---- RTA кнопка ----
  const graphBar = el('div', 'eq-graphbar');
  const rtaBtn = el('button', 'eq-rta-btn on', 'RTA');
  rtaBtn.title = 'Показать/скрыть живой спектр';
  graphBar.append(rtaBtn);
  card.append(graphBar);

  // ---- панель АЧХ ----
  const plotBox = el('div', 'lsp-eq-plot');
  const plotCv = el('canvas', 'lsp-eq-plot-cv');
  plotBox.append(plotCv);
  card.append(plotBox);

  // ---- лента выбора полосы (чипы 1..16) ----
  const chips = el('div', 'lsp-eq-chips');
  const chipEls = [];
  for (let b = 0; b < BANDS; ++b) {
    const c = el('button', 'lsp-eq-chip', String(b + 1));
    c.addEventListener('click', () => selectBand(b));
    chips.append(c); chipEls.push(c);
  }
  card.append(chips);

  // ---- панель выделенной полосы ----
  const panel = el('div', 'eq-panel');
  card.append(panel);

  let selBand = 0;
  // Реестр кнобов панели: индекс параметра → кноб (синхронная перетаскивании).
  const posKnobs = new Map();
  let plotData = [];
  let rta = null;
  let rtaSt = null;            // состояние относительной шкалы RTA (rtaScale)
  let rtaPrevT = 0;
  primeSampleRate();   // SR для формы полос (RBJ/APO)

  const Y = (db, h) => h / 2 - (db / DB_TOP) * (h / 2 - 2);

  const drawPlot = () => {
    const { w, h, ctx } = canvasDpr(plotCv);
    ctx.clearRect(0, 0, w, h);
    ctx.fillStyle = '#0b0d12'; ctx.fillRect(0, 0, w, h);

    // сетка — как в EQ8: горизонтали ±24/±12/0 с подписями, лог-частоты.
    ctx.lineWidth = 1;
    for (const db of [-24, -12, 0, 12, 24]) {
      const y = Y(db, h);
      ctx.strokeStyle = db === 0 ? '#3a3a48' : '#1e1e28';
      ctx.beginPath(); ctx.moveTo(0, y); ctx.lineTo(w, y); ctx.stroke();
      ctx.fillStyle = '#5b606a'; ctx.font = '10px sans-serif'; ctx.textAlign = 'left';
      ctx.fillText((db > 0 ? '+' : '') + db, 1, y - 2);
    }
    {
      const lblF = new Set([20, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000]);
      for (let dec = f0; dec <= f1; dec *= 10) {
        for (let m = 1; m <= 9; ++m) {
          const f = dec * m; if (f < f0 || f > f1) continue;
          const x = freqToX(f, w); const major = (m === 1);
          ctx.strokeStyle = major ? '#2a2a36' : '#16161f';
          ctx.beginPath(); ctx.moveTo(x, 0); ctx.lineTo(x, h); ctx.stroke();
          if (lblF.has(f)) { ctx.fillStyle = '#7b818c';
            ctx.fillText(f >= 1000 ? (f / 1000) + 'k' : String(f), x + 1, h - 3); }
        }
      }
    }

    // RTA — ТА ЖЕ dB-шкала, что у АЧХ (±DB_TOP): опорный уровень (пик спектра)
    // ставится на +10 дБ сетки (rtaScale) — спад на N дБ = N дБ по сетке.
    if (rta && rta.db && rta.db.length) {
      const rn = rta.db.length;
      const lo = rta.low_hz || 20, hi = rta.high_hz || 20000;
      const lgLo = Math.log(lo), lgHi = Math.log(hi);
      const nowT = performance.now();
      const dt = rtaPrevT ? Math.min(0.3, (nowT - rtaPrevT) / 1000) : 0.066;
      rtaPrevT = nowT;
      rtaSt = rtaScale(rtaSt, rta.db, { top: 10, dt });
      ctx.beginPath(); ctx.moveTo(0, h);
      for (let i = 0; i < rn; ++i) {
        const f = Math.exp(lgLo + (i / (rn - 1)) * (lgHi - lgLo));
        ctx.lineTo(freqToX(f, w), Y(Math.max(DB_BOT, Math.min(DB_TOP, rtaSt.map(rta.db[i]))), h));
      }
      ctx.lineTo(w, h); ctx.closePath();
      const gr = ctx.createLinearGradient(0, 0, 0, h);
      gr.addColorStop(0, 'rgba(120,200,255,0.26)'); gr.addColorStop(1, 'rgba(120,200,255,0.02)');
      ctx.fillStyle = gr; ctx.fill();
      ctx.strokeStyle = 'rgba(150,215,255,0.6)'; ctx.lineWidth = 1; ctx.stroke();
    }

    // нулевая линия
    ctx.strokeStyle = '#2c3546'; ctx.beginPath();
    ctx.moveTo(0, Y(0, h)); ctx.lineTo(w, Y(0, h)); ctx.stroke();

    // кривые отдельных фильтров (вклад каждой включённой полосы)
    drawBandCurves(w, h);

    // Суммарная АЧХ: считаем ЛОКАЛЬНО как сумму дБ всех полос (то же, что
    // делает каскад биквадов в ядре). Не зависим от /api/slot/plot: кривая
    // рисуется сразу, без мерцания и сетевых задержек. plotData (движок)
    // остаётся как запасной источник, если локально полос нет.
    {
      const sr = engineSampleRate();
      const N = Math.max(128, Math.round(w));
      const lgLo = Math.log(f0), lgHi = Math.log(f1);
      const active = [];
      for (let b = 0; b < BANDS; ++b) {
        const cty = UI_TO_CURVE[Math.round(val(idx(b, FIELD.TYPE)))];
        if (cty == null) continue;   // Off (null). ВАЖНО: Peak = 0 — это валидный тип!
        active.push({
          cty,
          f: val(idx(b, FIELD.FREQ)) || 1000,
          g: val(idx(b, FIELD.GAIN)) || 0,
          q: val(idx(b, FIELD.Q)) || 0.707,
        });
      }
      if (active.length || plotData.length) {
        ctx.beginPath();
        let first = true;
        for (let i = 0; i < N; ++i) {
          const fr = Math.exp(lgLo + (i / (N - 1)) * (lgHi - lgLo));
          const px = freqToX(fr, w);
          let db;
          if (active.length) {
            db = 0;
            for (const a of active) db += bandMagDb(a.cty, sr, a.f, a.g, a.q, fr);
          } else {
            // fallback: интерполируем данные движка по индексу
            const t = i / (N - 1) * (plotData.length - 1);
            const i0 = Math.floor(t), i1 = Math.min(plotData.length - 1, i0 + 1);
            db = plotData[i0] + (plotData[i1] - plotData[i0]) * (t - i0);
          }
          const py = Y(Math.max(DB_BOT, Math.min(DB_TOP, db)), h);
          first ? ctx.moveTo(px, py) : ctx.lineTo(px, py);
          first = false;
        }
        ctx.strokeStyle = '#4fc3f7'; ctx.lineWidth = 2; ctx.stroke();
        ctx.lineTo(w, Y(0, h)); ctx.lineTo(0, Y(0, h)); ctx.closePath();
        ctx.fillStyle = 'rgba(79,195,247,0.10)'; ctx.fill();
      }
    }

    // точки полос (кликабельны, выделенная крупнее)
    for (let b = 0; b < BANDS; ++b) {
      const ty = Math.round(val(idx(b, FIELD.TYPE)));
      if (ty === 0) continue;
      const f = val(idx(b, FIELD.FREQ)) || 1000;
      const g = val(idx(b, FIELD.GAIN)) || 0;
      const px = freqToX(f, w), py = Y(Math.max(DB_BOT, Math.min(DB_TOP, g)), h);
      const isSel = b === selBand;
      const col = BAND_COLORS[b % BAND_COLORS.length];
      ctx.beginPath(); ctx.arc(px, py, isSel ? 24 : 20, 0, 7);
      ctx.fillStyle = isSel ? col : '#123247'; ctx.fill();
      ctx.lineWidth = isSel ? 4 : 3;
      ctx.strokeStyle = col; ctx.stroke();
      ctx.font = 'bold 18px sans-serif'; ctx.textAlign = 'center'; ctx.textBaseline = 'middle';
      ctx.fillStyle = isSel ? '#06121b' : col;
      ctx.fillText(String(b + 1), px, py + 0.5);
    }
    ctx.textAlign = 'start'; ctx.textBaseline = 'alphabetic';
  };

  // Кривые отдельных фильтров: тонкая линия формы каждой включённой полосы
  // в её цвете (как в Pro-Q/LSP). Выделенная полоса — ярче и толще.
  const drawBandCurves = (w, h) => {
    const ctx = plotCv.getContext('2d');
    const sr = engineSampleRate();
    const N = 128, lgLo = Math.log(f0), lgHi = Math.log(f1);
    ctx.save();
    for (let b = 0; b < BANDS; ++b) {
      const uiTy = Math.round(val(idx(b, FIELD.TYPE)));
      const cty = UI_TO_CURVE[uiTy];
      if (cty == null) continue; // Off (null). Peak = 0 — валидный тип, не отбрасываем.
      const f = val(idx(b, FIELD.FREQ)) || 1000;
      const g = val(idx(b, FIELD.GAIN)) || 0;
      const q = val(idx(b, FIELD.Q)) || 0.707;
      const col = BAND_COLORS[b % BAND_COLORS.length];
      const isSel = b === selBand;
      ctx.beginPath();
      for (let i = 0; i < N; ++i) {
        const fr = Math.exp(lgLo + (i / (N - 1)) * (lgHi - lgLo));
        const db = bandMagDb(cty, sr, f, g, q, fr);
        const px = freqToX(fr, w);
        const py = Y(Math.max(DB_BOT, Math.min(DB_TOP, db)), h);
        i ? ctx.lineTo(px, py) : ctx.moveTo(px, py);
      }
      ctx.strokeStyle = col;
      ctx.globalAlpha = isSel ? 0.95 : 0.42;
      ctx.lineWidth = isSel ? 2 : 1.2;
      ctx.stroke();
    }
    ctx.restore();
  };

  // --- жесты внутри графика: выбор / перетаскивание / pinch Q / колесо Q ---
  const hitBand = (px, py, w, h, radius = 44) => {
    let best = -1, bestD = radius * radius;   // радиус попадания (палец)
    for (let b = 0; b < BANDS; ++b) {
      if (Math.round(val(idx(b, FIELD.TYPE))) === 0) continue;
      const f = val(idx(b, FIELD.FREQ)) || 1000, g = val(idx(b, FIELD.GAIN)) || 0;
      const bx = freqToX(f, w), by = Y(Math.max(DB_BOT, Math.min(DB_TOP, g)), h);
      const d = (bx - px) ** 2 + (by - py) ** 2;
      if (d < bestD) { bestD = d; best = b; }
    }
    return best;
  };
  const detachGestures = attachEqGestures(plotCv, {
    hit: (px, py, radius) => {
      const r = plotCv.getBoundingClientRect();
      const b = hitBand(px, py, r.width, r.height, radius);
      return b >= 0 ? { id: b } : null;
    },
    onSelect: (b) => { selBand = b; renderPanel(); drawPlot(); },
    onDrag: (b, px, py) => {
      const r = plotCv.getBoundingClientRect();
      const w = r.width, h = r.height;
      const freqP = params[idx(b, FIELD.FREQ)] || {};
      const gainP = params[idx(b, FIELD.GAIN)] || {};
      const f = Math.max(freqP.min ?? f0, Math.min(freqP.max ?? f1, xToFreq(px, w)));
      setP(idx(b, FIELD.FREQ), Math.round(f));
      // Gain доступен для Peak/Shelf (1,2,3); для cut/notch/bp не двигаем
      const ty = Math.round(val(idx(b, FIELD.TYPE)));
      if (ty >= 1 && ty <= 3) {
        // Y→дБ: h/2 = 0 дБ, масштаб DB_TOP на половину
        const db = (h / 2 - py) / (h / 2 - 2) * DB_TOP;
        const g = Math.max(gainP.min ?? DB_BOT, Math.min(gainP.max ?? DB_TOP, db));
        setP(idx(b, FIELD.GAIN), Math.round(g * 10) / 10);
      }
    },
    // Диапазон Q конкретной полосы (id); null → берём выделенную.
    qRange: (id) => {
      const b = (id == null) ? selBand : id;
      if (Math.round(val(idx(b, FIELD.TYPE))) === 0) return null;
      const p = params[idx(b, FIELD.Q)] || { min: 0.1, max: 20 };
      return { id: b, min: p.min ?? 0.1, max: p.max ?? 100, value: val(idx(b, FIELD.Q)) || 1 };
    },
    onQ: (b, q) => {
      const p = params[idx(b, FIELD.Q)] || { min: 0.1, max: 20 };
      const nq = Math.max(p.min ?? 0.1, Math.min(p.max ?? 100, q));
      setP(idx(b, FIELD.Q), Math.round(nq * 100) / 100);
    },
    onChange: () => drawPlot(),
  });

  // --- панель выделенной полосы ---
  const renderPanel = () => {
    panel.innerHTML = '';
    posKnobs.clear();
    const b = selBand;
    const ty = Math.round(val(idx(b, FIELD.TYPE)));
    const on = ty !== 0;

    // лента чипов — отметить активный/вкл + цвет полосы
    for (let i = 0; i < BANDS; ++i) {
      const onI = Math.round(val(idx(i, FIELD.TYPE))) !== 0;
      chipEls[i].classList.toggle('on', onI);
      chipEls[i].classList.toggle('sel', i === b);
      const col = BAND_COLORS[i % BAND_COLORS.length];
      chipEls[i].style.borderColor = onI ? col : '';
      chipEls[i].style.color = (onI && i !== b) ? col : '';
    }

    // верхняя строка: тип полосы
    const top = el('div', 'eq-panel-top');
    top.append(el('span', 'eq-lbl', `Полоса ${b + 1}`));
    const sel = el('select', 'eq-select');
    BAND_TYPES.forEach((nm, t) => { const o = el('option', null, nm); o.value = String(t); sel.append(o); });
    sel.value = String(ty);
    sel.addEventListener('change', () => {
      setP(idx(b, FIELD.TYPE), Number(sel.value));
      renderPanel(); drawPlot();
    });
    top.append(sel);
    panel.append(top);

    if (!on) return;

    // группа кнобов: Freq / Gain / Q (крупные, одна линия)
    const group = el('div', 'eq-group');
    group.append(el('div', 'eq-group-title', 'Параметры полосы'));
    const row = el('div', 'eq-knobs');
    group.append(row);

    const mk = (field, lbl) => {
      const i = idx(b, field);
      const p = params[i] || { min: 0, max: 1, def: 0 };
      const k = makeKnob({
        min: p.min, max: p.max, value: val(i),
        label: lbl, unit: field === FIELD.FREQ ? 'Hz' : field === FIELD.GAIN ? 'dB' : '',
        log: field !== FIELD.GAIN, size: KNOB_SIZE, hint: p.desc || '',
        onChange: (v) => { setP(i, v); drawPlot(); },
      });
      posKnobs.set(i, k);
      return k;
    };
    row.append(mk(FIELD.FREQ, 'Freq'), mk(FIELD.GAIN, 'Gain'), mk(FIELD.Q, 'Q'));
    panel.append(group);
  };

  const selectBand = (b) => { if (b < 0 || b >= BANDS) return; selBand = b; renderPanel(); drawPlot(); };

  // --- данные АЧХ ---
  let alive = true, tPlot = 0, wasConnected = false;
  const refreshPlotOnce = async () => {
    if (!alive) return;
    try {
      const d = await api.slotPlot(kind, ch, slotIdx, 0, 256);
      if (d?.data?.length) { plotData = d.data; drawPlot(); }
    } catch { /* ignore */ }
  };
  const refreshPlot = async () => {
    if (!alive) return;
    if (card.isConnected) wasConnected = true;
    else if (wasConnected) { alive = false; return; }
    await refreshPlotOnce();
    if (alive) tPlot = setTimeout(refreshPlot, 400);
  };

  // --- RTA вкл/выкл ---
  const rtaTarget = (kind === 'master') ? null : { kind, ch, slot: slotIdx };
  let rtaOn = true, stopRta = null;
  const startRta = () => {
    if (stopRta) return;
    stopRta = startSpectrum(card, (s) => { rta = s; drawPlot(); }, 66, rtaTarget);
  };
  const stopRtaNow = () => {
    if (stopRta) { stopRta(); stopRta = null; }
    rta = null;
    rtaSt = null; rtaPrevT = 0;
    if (kind !== 'master') { try { api.spectrumTap(kind, -1, -1); } catch { /* ignore */ } }
    drawPlot();
  };
  rtaBtn.addEventListener('click', () => {
    rtaOn = !rtaOn; rtaBtn.classList.toggle('on', rtaOn);
    if (rtaOn) startRta(); else stopRtaNow();
  });

  renderPanel();
  drawPlot();
  tPlot = setTimeout(refreshPlot, 30);
  startRta();

  let ro = null;
  if (typeof ResizeObserver !== 'undefined') { ro = new ResizeObserver(() => drawPlot()); ro.observe(plotBox); }

  const origRemove = card.remove.bind(card);
  card.remove = () => { alive = false; clearTimeout(tPlot); clearTimeout(plotKickTimer);
    detachGestures && detachGestures();
    ro && ro.disconnect();
    stopRta && stopRta();
    if (kind !== 'master') { try { api.spectrumTap(kind, -1, -1); } catch { /* движок выключен */ } }
    origRemove(); };
  return card;
}
