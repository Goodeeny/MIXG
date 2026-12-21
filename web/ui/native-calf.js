/* ==========================================================================
   MIX.G — UI нативных Calf-ядер (Chorus / Phaser).

   Повторяет характер плагинов Calf Studio Gear:
     * крупная панель АЧХ (log-ая ось 20 Гц…20 кГц): кривая |H(f)|,
       считается в ядре (plot kind=0 через /api/slot/plot);
     * два VU-метра уровня выхода L/R (пик ~20 дБ/с) из /api/slot/meters;
     * сетка ручек по реальным параметрам ядра.

   Экран общий для обоих (структура params одинакова), отличается только
   заголовок/бренд.
   ========================================================================== */

import { el, makeKnob, canvasDpr, KNOB_SIZE } from './native-controls.js';
import { api } from './api-client.js';

function freqToX(f, w) {
  const f0 = 20, f1 = 20000;
  return (Math.log(f / f0) / Math.log(f1 / f0)) * w;
}

function niceName(n) {
  if (!n) return '';
  return String(n).replace(/_/g, ' ').replace(/\b\w/g, c => c.toUpperCase());
}

export function renderCalf({ params, setParam, onBypass, bypass, kind, ch, slotIdx,
                             label = 'Calf', type = '' }) {
  const prm = (i) => params[i] || { min: 0, max: 1, def: 0, value: 0 };
  const val = (i) => { const p = params[i]; return p && Number.isFinite(p.value) ? p.value : (p?.def ?? 0); };
  const setP = (i, v) => { setParam(i, v); if (params[i]) params[i].value = v; kickPlot(); };

  let plotKickTimer = 0, plotKickLast = 0;
  const kickPlot = () => {
    if (plotKickTimer) return;
    const now = performance.now();
    const wait = Math.max(0, 60 - (now - plotKickLast));
    plotKickTimer = setTimeout(() => { plotKickTimer = 0; plotKickLast = performance.now(); refreshPlotOnce(); }, wait);
  };

  const card = el('div', 'slot-card lsp-card' + (bypass ? ' bypassed' : ''));

  // Шапка: бренд + имя + bypass.
  const head = el('div', 'slot-head');
  const brand = el('span', 'lsp-brand', '◈ Calf');
  const name = el('span', 'slot-name', label);
  const tag = el('span', 'slot-tag', 'native');
  const bypassBtn = el('button', 'slot-bypass' + (bypass ? ' on' : ''), 'BYPASS');
  bypassBtn.addEventListener('click', () => onBypass?.(!card.classList.contains('bypassed')));
  head.append(brand, name, tag, bypassBtn);
  card.append(head);

  // Основная зона: слева — АЧХ, справа — VU L/R.
  const main = el('div', 'lsp-main');
  const plotBox = el('div', 'lsp-plot');
  const plotCv = el('canvas', 'lsp-plot-cv');
  plotBox.append(plotCv);

  const meterBox = el('div', 'calf-vu');
  const mkVuCol = (capTxt) => {
    const cv = el('canvas', 'calf-vu-cv');
    const cap = el('div', 'calf-vu-cap', capTxt);
    const box = el('div', 'calf-vu-col');
    box.append(cap, cv);
    return { box, cv };
  };
  const vuL = mkVuCol('L');
  const vuR = mkVuCol('R');
  meterBox.append(vuL.box, vuR.box);
  main.append(plotBox, meterBox);
  card.append(main);

  // Сетка ручек (пропускаем служебные).
  const grid = el('div', 'lsp-knobs');
  params.forEach((p, i) => {
    const nm = (p.name || '').toLowerCase();
    if (nm === 'reset') { /* сброс — прячем в сетку как кнопку ниже не будем */ }
    const k = makeKnob({
      min: p.min, max: p.max, value: val(i),
      label: niceName(p.name), unit: p.unit || '',
      log: !!(p.log && p.min > 0), size: KNOB_SIZE,
      hint: p.desc || '',
      onChange: (v) => setP(i, v),
    });
    if (p.kind === 1) k.setStep?.(1);
    grid.append(k);
  });
  card.append(grid);

  // ---- АЧХ ----
  let plotData = [];
  const drawPlot = () => {
    const { w, h, ctx } = canvasDpr(plotCv);
    ctx.clearRect(0, 0, w, h);
    ctx.fillStyle = '#0b0d12'; ctx.fillRect(0, 0, w, h);
    // dB-диапазон -24..+24.
    const dBtop = 24, dBbot = -24;
    const Y = db => h / 2 - (db / 24) * (h / 2 - 2);
    // Сетка.
    ctx.strokeStyle = '#1a1f29'; ctx.lineWidth = 1;
    for (let db = -24; db <= 24; db += 6) {
      const y = Y(db); ctx.beginPath(); ctx.moveTo(0, y); ctx.lineTo(w, y); ctx.stroke();
    }
    [30, 100, 300, 1000, 3000, 10000].forEach(f => {
      const x = freqToX(f, w); ctx.beginPath(); ctx.moveTo(x, 0); ctx.lineTo(x, h); ctx.stroke();
    });
    // Нулевая линия.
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
      ctx.fillText('— no response data —', w / 2, h / 2); return;
    }
    const n = plotData.length;
    const X = i => (i / (n - 1)) * w;
    ctx.strokeStyle = '#4fc3f7'; ctx.lineWidth = 2; ctx.beginPath();
    plotData.forEach((d, i) => {
      const px = X(i), py = Y(Math.max(dBbot, Math.min(dBtop, d)));
      i ? ctx.lineTo(px, py) : ctx.moveTo(px, py);
    });
    ctx.stroke();
    // Заливка под кривой к 0 дБ.
    ctx.lineTo(w, Y(0)); ctx.lineTo(0, Y(0)); ctx.closePath();
    ctx.fillStyle = 'rgba(79,195,247,0.10)'; ctx.fill();
  };

  // ---- VU L/R ----
  let meters = [-120, -120];
  const drawVu = (cv, db) => {
    const { w, h, ctx } = canvasDpr(cv);
    ctx.clearRect(0, 0, w, h);
    ctx.fillStyle = '#0b0d12'; ctx.fillRect(0, 0, w, h);
    // Шкала -60..+6 dB.
    const top = 6, bot = -60;
    const frac = Math.max(0, Math.min(1, (db - bot) / (top - bot)));
    const bh = h * frac;
    const grad = ctx.createLinearGradient(0, h, 0, 0);
    grad.addColorStop(0, '#3ddc84'); grad.addColorStop(0.7, '#ffd54f'); grad.addColorStop(1, '#ff5252');
    ctx.fillStyle = grad; ctx.fillRect(0, h - bh, w, bh);
    // Риски.
    ctx.strokeStyle = 'rgba(255,255,255,0.12)'; ctx.lineWidth = 1;
    [-48, -36, -24, -12, 0].forEach(d => {
      const y = h - ((d - bot) / (top - bot)) * h;
      ctx.beginPath(); ctx.moveTo(0, y); ctx.lineTo(w, y); ctx.stroke();
    });
    ctx.strokeStyle = '#2a2a36'; ctx.strokeRect(0.5, 0.5, w - 1, h - 1);
  };

  let alive = true, tPlot = 0, tMeter = 0, wasConnected = false;
  const guard = () => {
    if (card.isConnected) { wasConnected = true; return true; }
    if (wasConnected) { alive = false; }
    return false;
  };

  const refreshPlotOnce = async () => {
    if (!alive) return;
    try {
      const d = await api.slotPlot(kind, ch, slotIdx, 0, 128);
      if (d?.data?.length) { plotData = d.data; drawPlot(); }
    } catch { /* ignore */ }
  };
  const refreshPlot = async () => {
    if (!guard() && wasConnected) return;
    if (!alive) return;
    await refreshPlotOnce();
    if (alive) tPlot = setTimeout(refreshPlot, 400);
  };
  const pollMeter = async () => {
    if (!alive) return;
    if (!guard() && wasConnected) return;
    try {
      const r = await api.slotMeters(kind, ch, slotIdx);
      const m = r?.meters || [];
      meters = [m[0] ?? -120, m[1] ?? m[0] ?? -120];
      drawVu(vuL.cv, meters[0]);
      drawVu(vuR.cv, meters[1]);
    } catch { /* ignore */ }
    if (alive) tMeter = setTimeout(pollMeter, 90);
  };

  drawPlot();
  drawVu(vuL.cv, -120);
  drawVu(vuR.cv, -120);
  // Стартуем после вставки в DOM (иначе isConnected=false сразу).
  tPlot = setTimeout(refreshPlot, 30);
  tMeter = setTimeout(pollMeter, 30);

  const origRemove = card.remove.bind(card);
  card.remove = () => { alive = false; clearTimeout(tPlot); clearTimeout(tMeter); origRemove(); };
  return card;
}
