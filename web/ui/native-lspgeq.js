/* ==========================================================================
   MIX.G — UI нативного LSP Graphic EQ x32 (тип "lspgeq32").

   Классический графический эквалайзер: 32 вертикальных слайдера (gain
   каждой ISO-полосы −24..+24 дБ) над общей панелью АЧХ (log 20 Гц…20 кГц).
   АЧХ считается тем же Equalizer::freq_chart() через /api/slot/plot.
   Гейн-параметры — первые 32 (indices 0..31); глобальные — далее.
   ========================================================================== */

import { el, canvasDpr, startSpectrum, rtaScale } from './native-controls.js';
import { api } from './api-client.js';

const BANDS = 32;

// Частота полосы b (совпадает с LspGraphicEq.cpp: 20*1000^t).
function bandFreq(b) { return 20 * Math.pow(1000, b / (BANDS - 1)); }
function fmtFreq(f) { return f >= 1000 ? (f / 1000).toFixed(f >= 10000 ? 0 : 1) + 'k' : Math.round(f); }

function freqToX(f, w, f0 = 20, f1 = 20000) {
  return (Math.log(f / f0) / Math.log(f1 / f0)) * w;
}

export function renderLspGraphicEq({ params, setParam, onBypass, bypass, kind, ch, slotIdx,
                                     type, label }) {
  const val = (i) => { const p = params[i]; return p && Number.isFinite(p.value) ? p.value : (p?.def ?? 0); };
  let kickTimer = 0, kickLast = 0;
  const kick = () => {
    if (kickTimer) return;
    const wait = Math.max(0, 50 - (performance.now() - kickLast));
    kickTimer = setTimeout(() => { kickTimer = 0; kickLast = performance.now(); refreshPlotOnce(); }, wait);
  };
  const setGain = (i, v) => { setParam(i, v); if (params[i]) params[i].value = v; kick(); };

  const card = el('div', 'slot-card lsp-card lsp-geq' + (bypass ? ' bypassed' : ''));

  // ---- шапка ----
  const head = el('div', 'slot-head');
  const brand = el('span', 'lsp-brand', '◈ LSP');
  const name = el('span', 'slot-name', label || 'LSP Graphic EQ');
  const tag = el('span', 'slot-tag', 'нативный');
  const bypassBtn = el('button', 'slot-bypass' + (bypass ? ' on' : ''), 'BYPASS');
  bypassBtn.addEventListener('click', () => onBypass?.(!card.classList.contains('bypassed')));
  head.append(brand, name, tag, bypassBtn);
  card.append(head);

  // ---- панель АЧХ ----
  const plotBox = el('div', 'lsp-eq-plot');
  const plotCv = el('canvas', 'lsp-eq-plot-cv');
  plotBox.append(plotCv);
  card.append(plotBox);

  // ---- ползунки полос ----
  const sliders = el('div', 'lsp-geq-sliders');
  const bands = [];
  for (let b = 0; b < BANDS; ++b) {
    const col = el('div', 'lsp-geq-col');
    const track = el('div', 'lsp-geq-track');
    const fill = el('div', 'lsp-geq-fill');
    const thumb = el('div', 'lsp-geq-thumb');
    track.append(fill, thumb);
    const cap = el('div', 'lsp-geq-cap', fmtFreq(bandFreq(b)));
    col.append(track, cap);
    sliders.append(col);

    const min = params[b]?.min ?? -24, max = params[b]?.max ?? 24;
    let v = val(b);
    const render = () => {
      const f = (v - min) / (max - min);          // 0..1
      const fromMid = (0 - min) / (max - min);    // позиция нуля
      // Заливка от нуля к текущему значению.
      const lo = Math.min(f, fromMid), hi = Math.max(f, fromMid);
      fill.style.bottom = (lo * 100) + '%';
      fill.style.height = ((hi - lo) * 100) + '%';
      thumb.style.bottom = 'calc(' + (f * 100) + '% - 5px)';
    };
    render();
    // Подсказка при наведении.
    const hintText = () => 'Полоса ' + fmtFreq(bandFreq(b)) + ' Гц: ' + (v >= 0 ? '+' : '') + v.toFixed(1) + ' дБ';
    const emit = (show) => document.dispatchEvent(new CustomEvent('mixg-hint', { detail: { text: show ? hintText() : '' } }));
    track.addEventListener('pointerenter', () => emit(true));
    track.addEventListener('pointerleave', () => { if (!drag) emit(false); });

    let drag = null;
    const apply = (clientY) => {
      const r = track.getBoundingClientRect();
      const f = Math.max(0, Math.min(1, 1 - (clientY - r.top) / r.height));
      v = min + f * (max - min);
      v = Math.round(v * 2) / 2;                  // шаг 0.5 дБ
      render();
      setGain(b, v);
      emit(true);
    };
    const onMove = (e) => { if (drag !== null && e.pointerId === drag) apply(e.clientY); };
    const onUp = () => { if (drag === null) return; drag = null;
      window.removeEventListener('pointermove', onMove); window.removeEventListener('pointerup', onUp);
      emit(false); };
    track.addEventListener('pointerdown', (e) => {
      e.preventDefault(); drag = e.pointerId; apply(e.clientY); emit(true);
      window.addEventListener('pointermove', onMove); window.addEventListener('pointerup', onUp);
    });
    track.addEventListener('dblclick', () => { v = 0; render(); setGain(b, v); emit(true); });

    bands.push({ render, set: (nv) => { v = nv; render(); } });
  }
  card.append(sliders);

  // ---- АЧХ ----
  let plotData = [];
  let rta = null;    // { db:[…], low_hz, high_hz } — живой спектр ПОСЛЕ слота
  let rtaSt = null;  // относительная шкала RTA (rtaScale: та же dB-сетка, что у АЧХ)
  let rtaPrevT = 0;
  const drawPlot = () => {
    const { w, h, ctx } = canvasDpr(plotCv);
    ctx.clearRect(0, 0, w, h);
    ctx.fillStyle = '#0b0d12'; ctx.fillRect(0, 0, w, h);
    const dBtop = 24, dBbot = -24;
    const Y = db => h / 2 - (db / 24) * (h / 2 - 2);
    ctx.strokeStyle = '#1a1f29'; ctx.lineWidth = 1;
    for (let db = -24; db <= 24; db += 6) { const y = Y(db); ctx.beginPath(); ctx.moveTo(0, y); ctx.lineTo(w, y); ctx.stroke(); }
    [30, 100, 300, 1000, 3000, 10000].forEach(f => { const x = freqToX(f, w); ctx.beginPath(); ctx.moveTo(x, 0); ctx.lineTo(x, h); ctx.stroke(); });

    // --- RTA (спектр после слота) — заливка ПОД АЧХ ---
    // Вертикаль — ТА ЖЕ dB-шкала, что у АЧХ (±24): опорный уровень (пик
    // спектра) ставится на +10 дБ сетки (rtaScale), чтобы спад в дБ
    // читался по сетке и совпадал с кривой фильтра.
    if (rta && rta.db && rta.db.length) {
      const n = rta.db.length;
      const lo = rta.low_hz || 20, hi = rta.high_hz || 20000;
      const lgLo = Math.log(lo), lgHi = Math.log(hi);
      const nowT = performance.now();
      const dt = rtaPrevT ? Math.min(0.3, (nowT - rtaPrevT) / 1000) : 0.066;
      rtaPrevT = nowT;
      rtaSt = rtaScale(rtaSt, rta.db, { top: 10, dt });
      const Ys = db => Y(Math.max(dBbot, Math.min(dBtop, db)));
      ctx.beginPath(); ctx.moveTo(0, h);
      for (let i = 0; i < n; ++i) {
        const f = Math.exp(lgLo + (i / (n - 1)) * (lgHi - lgLo));
        ctx.lineTo(freqToX(f, w), Ys(rtaSt.map(rta.db[i])));
      }
      ctx.lineTo(w, h); ctx.closePath();
      const gr = ctx.createLinearGradient(0, 0, 0, h);
      gr.addColorStop(0, 'rgba(120,200,255,0.28)'); gr.addColorStop(1, 'rgba(120,200,255,0.02)');
      ctx.fillStyle = gr; ctx.fill();
      ctx.strokeStyle = 'rgba(150,215,255,0.65)'; ctx.lineWidth = 1; ctx.stroke();
    }

    ctx.strokeStyle = '#2c3546'; ctx.lineWidth = 1; ctx.beginPath(); ctx.moveTo(0, Y(0)); ctx.lineTo(w, Y(0)); ctx.stroke();
    ctx.fillStyle = '#5b606a'; ctx.font = '9px ui-monospace,monospace'; ctx.textAlign = 'center';
    [100, 1000, 10000].forEach(f => { const x = freqToX(f, w); ctx.fillText(f >= 1000 ? (f / 1000) + 'k' : String(f), x, h - 3); });
    if (!plotData.length) return;
    const n = plotData.length;
    const X = i => (i / (n - 1)) * w;
    ctx.strokeStyle = '#4fc3f7'; ctx.lineWidth = 2; ctx.beginPath();
    plotData.forEach((d, i) => { const px = X(i), py = Y(Math.max(dBbot, Math.min(dBtop, d))); i ? ctx.lineTo(px, py) : ctx.moveTo(px, py); });
    ctx.stroke();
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
    if (card.isConnected) wasConnected = true;
    else if (wasConnected) { alive = false; return; }
    await refreshPlotOnce();
    if (alive) tPlot = setTimeout(refreshPlot, 400);
  };
  tPlot = setTimeout(refreshPlot, 30);
  drawPlot();

  // RTA: живой спектр ПОСЛЕ этого эквалайзера (тап слота) / мастер-выход.
  const rtaTarget = (kind === 'master') ? null : { kind, ch, slot: slotIdx };
  const stopRta = startSpectrum(card, (s) => { rta = s; drawPlot(); }, 66, rtaTarget);

  const origRemove = card.remove.bind(card);
  card.remove = () => { alive = false; clearTimeout(tPlot); clearTimeout(kickTimer);
    stopRta && stopRta();
    if (kind !== 'master') { try { api.spectrumTap(kind, -1, -1); } catch { /* движок выключен */ } }
    origRemove(); };
  return card;
}
