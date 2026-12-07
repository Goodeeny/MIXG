/* ==========================================================================
   MIX.G — UI нативного LSP Parametric EQ x16 (тип "lspeq16").

   Функциональность:
     * Крупная панель АЧХ (log-ось 20 Гц…20 кГц, dB): кривая считается тем же
       Equalizer::freq_chart() в движке через /api/slot/plot (kind=0).
     * 16 полос: каждая — строка [type-селектор, freq, gain, Q]. Кнобы по
       РЕАЛЬНЫМ параметрам (индексы band*4 + поле). Тип — компактный select.
     * Выключенные полосы (type=Off) визуально приглушены.
   ========================================================================== */

import { el, makeKnob, canvasDpr, startSpectrum } from './native-controls.js';
import { api } from './api-client.js';

// Порядок должен совпадать с mapType() в LspEq.cpp.
const BAND_TYPES = [
  'Off', 'Peak', 'Low Shelf', 'High Shelf', 'Hi-Pass', 'Lo-Pass', 'Notch', 'Band-Pass',
];

const FIELD = { TYPE: 0, FREQ: 1, GAIN: 2, Q: 3 };
const BANDS = 16;

// Логарифмическая шкала частот для оси X панели АЧХ.
function freqToX(f, w) {
  const f0 = 20, f1 = 20000;
  return (Math.log(f / f0) / Math.log(f1 / f0)) * w;
}

export function renderLspEq({ params, setParam, onBypass, bypass, kind, ch, slotIdx, type, label }) {
  const val = (i) => { const p = params[i]; return p && Number.isFinite(p.value) ? p.value : (p?.def ?? 0); };
  let plotKickTimer = 0, plotKickLast = 0;
  const kickPlot = () => {
    if (plotKickTimer) return;
    const wait = Math.max(0, 50 - (performance.now() - plotKickLast));
    plotKickTimer = setTimeout(() => { plotKickTimer = 0; plotKickLast = performance.now(); refreshPlotOnce(); }, wait);
  };
  const setP = (i, v) => { setParam(i, v); if (params[i]) params[i].value = v; kickPlot(); };
  const idx = (b, f) => b * 4 + f;

  const card = el('div', 'slot-card lsp-card lsp-eq' + (bypass ? ' bypassed' : ''));

  // ---- шапка ----
  const head = el('div', 'slot-head');
  const brand = el('span', 'lsp-brand', '◈ LSP');
  const name = el('span', 'slot-name', label || 'LSP Parametric EQ');
  const tag = el('span', 'slot-tag', 'нативный');
  const bypassBtn = el('button', 'slot-bypass' + (bypass ? ' on' : ''), 'BYPASS');
  bypassBtn.addEventListener('click', () => onBypass?.(!bypass));
  head.append(brand, name, tag, bypassBtn);
  card.append(head);

  // ---- панель АЧХ ----
  const plotBox = el('div', 'lsp-eq-plot');
  const plotCv = el('canvas', 'lsp-eq-plot-cv');
  plotBox.append(plotCv);
  card.append(plotBox);

  // ---- полосы ----
  const bandsWrap = el('div', 'lsp-eq-bands');
  const bandRows = [];
  for (let b = 0; b < BANDS; ++b) {
    const row = el('div', 'lsp-eq-band');
    const num = el('span', 'lsp-eq-bn', String(b + 1));
    // type select
    const sel = el('select', 'lsp-eq-type');
    BAND_TYPES.forEach((nm, t) => {
      const o = el('option', '', nm); o.value = String(t); sel.append(o);
    });
    sel.value = String(Math.round(val(idx(b, FIELD.TYPE))));
    sel.addEventListener('change', () => {
      setP(idx(b, FIELD.TYPE), Number(sel.value));
      row.classList.toggle('off', Number(sel.value) === 0);
    });

    const mk = (field, size = 40) => {
      const p = params[idx(b, field)];
      return makeKnob({
        min: p?.min ?? 0, max: p?.max ?? 1,
        value: val(idx(b, field)),
        label: field === FIELD.FREQ ? 'Freq' : field === FIELD.GAIN ? 'Gain' : 'Q',
        unit: field === FIELD.FREQ ? 'Hz' : field === FIELD.GAIN ? 'dB' : '',
        log: field !== FIELD.GAIN, size,
        hint: p?.desc || '',
        onChange: (v) => setP(idx(b, field), v),
      });
    };
    const kFreq = mk(FIELD.FREQ), kGain = mk(FIELD.GAIN), kQ = mk(FIELD.Q);
    row.append(num, sel, kFreq, kGain, kQ);
    row.classList.toggle('off', Number(sel.value) === 0);
    bandsWrap.append(row);
    bandRows.push({ row, sel });
  }
  card.append(bandsWrap);

  // ---- АЧХ ----
  let plotData = [];
  let rta = null;   // живой спектр после слота
  const drawPlot = () => {
    const { w, h, ctx } = canvasDpr(plotCv);
    ctx.clearRect(0, 0, w, h);
    ctx.fillStyle = '#0b0d12'; ctx.fillRect(0, 0, w, h);

    // dB-диапазон: -24..+24 (совпадает с диапазоном gain полос).
    const dBtop = 24, dBbot = -24;
    const Y = db => h / 2 - (db / 24) * (h / 2 - 2);
    // Сетка: горизонтали по 6 дБ, вертикали по декадам.
    ctx.strokeStyle = '#1a1f29'; ctx.lineWidth = 1;
    for (let db = -24; db <= 24; db += 6) {
      const y = Y(db); ctx.beginPath(); ctx.moveTo(0, y); ctx.lineTo(w, y); ctx.stroke();
    }
    [30, 100, 300, 1000, 3000, 10000].forEach(f => {
      const x = freqToX(f, w); ctx.beginPath(); ctx.moveTo(x, 0); ctx.lineTo(x, h); ctx.stroke();
    });

    // --- RTA: спектр после слота, заливка под АЧХ ---
    if (rta && rta.db && rta.db.length) {
      const rn = rta.db.length;
      const lo = rta.low_hz || 20, hi = rta.high_hz || 20000;
      const lgLo = Math.log(lo), lgHi = Math.log(hi);
      const sTop = 6, sBot = -108;
      const Ys = db => h - Math.max(0, Math.min(1, (db - sBot) / (sTop - sBot))) * h;
      ctx.beginPath(); ctx.moveTo(0, h);
      for (let i = 0; i < rn; ++i) {
        const f = Math.exp(lgLo + (i / (rn - 1)) * (lgHi - lgLo));
        ctx.lineTo(freqToX(f, w), Ys(rta.db[i]));
      }
      ctx.lineTo(w, h); ctx.closePath();
      const gr = ctx.createLinearGradient(0, 0, 0, h);
      gr.addColorStop(0, 'rgba(120,200,255,0.26)'); gr.addColorStop(1, 'rgba(120,200,255,0.02)');
      ctx.fillStyle = gr; ctx.fill();
      ctx.strokeStyle = 'rgba(150,215,255,0.6)'; ctx.lineWidth = 1; ctx.stroke();
    }

    // Нулевая линия ярче.
    ctx.strokeStyle = '#2c3546'; ctx.beginPath();
    ctx.moveTo(0, Y(0)); ctx.lineTo(w, Y(0)); ctx.stroke();
    // Подписи частот.
    ctx.fillStyle = '#5b606a'; ctx.font = '9px ui-monospace,monospace'; ctx.textAlign = 'center';
    [100, 1000, 10000].forEach(f => {
      const x = freqToX(f, w);
      ctx.fillText(f >= 1000 ? (f / 1000) + 'k' : String(f), x, h - 3);
    });

    if (!plotData.length) {
      ctx.fillStyle = '#4a5160'; ctx.font = '12px sans-serif'; ctx.textAlign = 'center';
      ctx.fillText('— нет данных АЧХ —', w / 2, h / 2); return;
    }
    // Кривая: plotData[i] — dB на лог-сетке 20..20000 (i/(n-1)).
    const n = plotData.length;
    const X = i => (i / (n - 1)) * w;
    ctx.strokeStyle = '#4fc3f7'; ctx.lineWidth = 2; ctx.beginPath();
    plotData.forEach((d, i) => {
      const px = X(i), py = Y(Math.max(dBbot, Math.min(dBtop, d)));
      i ? ctx.lineTo(px, py) : ctx.moveTo(px, py);
    });
    ctx.stroke();
    // Заливка под кривой до 0 дБ.
    ctx.lineTo(w, Y(0)); ctx.lineTo(0, Y(0)); ctx.closePath();
    ctx.fillStyle = 'rgba(79,195,247,0.10)'; ctx.fill();
  };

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
    // Первый тик может случиться ДО вставки карточки в DOM (isConnected=false).
    // Считаем карточку «мёртвой» только если она была в DOM и потом исчезла.
    if (card.isConnected) wasConnected = true;
    else if (wasConnected) { alive = false; return; }
    await refreshPlotOnce();
    if (alive) tPlot = setTimeout(refreshPlot, 400);
  };
  // Первый запуск — после текущего кадра (когда карточка уже в DOM и есть размеры).
  tPlot = setTimeout(refreshPlot, 30);
  drawPlot();

  // RTA: живой спектр ПОСЛЕ этого эквалайзера (тап слота) / мастер-выход.
  const rtaTarget = (kind === 'master') ? null : { kind, ch, slot: slotIdx };
  const stopRta = startSpectrum(card, (s) => { rta = s; drawPlot(); }, 66, rtaTarget);

  const origRemove = card.remove.bind(card);
  card.remove = () => { alive = false; clearTimeout(tPlot); clearTimeout(plotKickTimer);
    stopRta && stopRta();
    if (kind !== 'master') { try { api.spectrumTap(kind, -1, -1); } catch { /* движок выключен */ } }
    origRemove(); };
  return card;
}
