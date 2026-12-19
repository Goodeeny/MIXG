/* ==========================================================================
   MIX.G — UI нативных LSP-плагинов (Gate/Compressor/Limiter/EQ/…).

   Общий экран для любых ядер семейства LSP (тип "lsp*"): рисуем ручки по
   РЕАЛЬНЫМ параметрам ядра (имена/диапазоны/log/unit из /api/slot/params) и
   живые данные для визуализации:
     * GR-метр (из /api/slot/meters);
     * кривая (transfer/АЧХ) из /api/slot/plot, если ядро её отдаёт;
     * снимок-огибающая из /api/slot/capture, если есть.

   Раскладка повторяет характер LSP: крупная панель графика сверху, сетка
   ручек ниже, светодиод-метр GR сбоку. Логотип-место оставлено (brand).
   ========================================================================== */

import { el, makeKnob, canvasDpr, KNOB_SIZE } from './native-controls.js';
import { api } from './api-client.js';

// Красивый короткий заголовок из машинного имени ("attack_threshold" → "Attack Thr").
function niceName(n) {
  if (!n) return '';
  const t = String(n).replace(/_/g, ' ');
  return t.replace(/\b\w/g, c => c.toUpperCase());
}

export function renderLsp({ params, setParam, onBypass, bypass, kind, ch, slotIdx, host,
                            label = 'LSP', type = '' }) {
  const prm = (i) => params[i] || { min: 0, max: 1, def: 0, value: 0 };
  const val = (i) => { const p = params[i]; return p && Number.isFinite(p.value) ? p.value : (p?.def ?? 0); };
  // Перерисовка графика при изменении параметра — throttle (~50мс): первый
  // вызов сразу, затем не чаще раза в 50мс (trailing). Так кривая плавно идёт
  // за ручкой, а не прыгает раз в полсекунды.
  let plotKickTimer = 0, plotKickLast = 0;
  const kickPlot = () => {
    if (plotKickTimer) return;               // уже запланировано — не плодим
    const now = performance.now();
    const wait = Math.max(0, 50 - (now - plotKickLast));
    plotKickTimer = setTimeout(() => { plotKickTimer = 0; plotKickLast = performance.now(); refreshPlotOnce(); }, wait);
  };
  const setP = (i, v) => { setParam(i, v); if (params[i]) params[i].value = v; kickPlot(); };

  const card = el('div', 'slot-card lsp-card' + (bypass ? ' bypassed' : ''));
  // Шапка: бренд-место + имя + bypass.
  const head = el('div', 'slot-head');
  const brand = el('span', 'lsp-brand', type.startsWith('calf') ? '◈ Calf' : '◈ LSP');
  const name = el('span', 'slot-name', label);
  const tag = el('span', 'slot-tag', 'нативный');
  const bypassBtn = el('button', 'slot-bypass' + (bypass ? ' on' : ''), 'BYPASS');
  bypassBtn.addEventListener('click', () => onBypass?.(!card.classList.contains('bypassed')));
  head.append(brand, name, tag, bypassBtn);
  card.append(head);

  // Основная зона: слева — график (transfer) + огибающая, справа — GR-метр.
  const main = el('div', 'lsp-main');
  const leftCol = el('div', 'lsp-leftcol');
  const plotBox = el('div', 'lsp-plot');
  const plotCv = el('canvas', 'lsp-plot-cv');
  plotBox.append(plotCv);
  // Панель огибающей (capture): история env/GR ядра.
  const envBox = el('div', 'lsp-env');
  const envCv = el('canvas', 'lsp-env-cv');
  envBox.append(el('div', 'lsp-env-cap', 'ENV'), envCv);
  leftCol.append(plotBox, envBox);
  const meterBox = el('div', 'lsp-meter');
  const meterCv = el('canvas', 'lsp-meter-cv');
  const meterVal = el('div', 'lsp-meter-val', '0.0 dB');
  meterBox.append(el('div', 'lsp-meter-cap', 'GR'), meterCv, meterVal);
  main.append(leftCol, meterBox);
  card.append(main);

  // Сетка ручек.
  const grid = el('div', 'lsp-knobs');
  const knobs = [];
  params.forEach((p, i) => {
    // Служебные/видимости не показываем.
    const nm = (p.name || '').toLowerCase();
    if (nm.includes('visibility') || nm.includes('clear graph') || nm.includes('bypass')) return;
    const k = makeKnob({
      min: p.min, max: p.max, value: val(i),
      label: niceName(p.name), unit: p.unit || '',
      log: !!(p.log && p.min > 0), size: KNOB_SIZE,
      hint: p.desc || '',
      onChange: (v) => setP(i, v),
    });
    if (p.kind === 1) k.setStep?.(1);
    knobs.push({ i, k, p });
    grid.append(k);
  });
  card.append(grid);

  // ---- динамика: график и метр ----
  let plotMode = null;      // { index, kind, arg0, arg1 }
  let plotData = [];
  let gr = 0;

  const drawPlot = () => {
    const { w, h, ctx } = canvasDpr(plotCv);
    ctx.clearRect(0, 0, w, h);
    // фон-сетка
    ctx.fillStyle = '#0b0d12'; ctx.fillRect(0, 0, w, h);
    ctx.strokeStyle = '#1e2430'; ctx.lineWidth = 1;
    for (let i = 1; i < 4; ++i) {
      const y = h * i / 4;
      ctx.beginPath(); ctx.moveTo(0, y); ctx.lineTo(w, y); ctx.stroke();
    }
    if (!plotData.length) {
      ctx.fillStyle = '#4a5160'; ctx.font = '12px sans-serif'; ctx.textAlign = 'center';
      ctx.fillText('— нет графика —', w / 2, h / 2);
      return;
    }
    // Диапазон по arg0/arg1 (plot transfer: вход dB → выход dB).
    const a0 = plotMode?.arg0 ?? -60, a1 = plotMode?.arg1 ?? 0;
    const yMin = a0 - (a1 - a0), yMax = a1 + (a1 - a0) * 0.1;
    const X = i => (i / (plotData.length - 1)) * w;
    const Y = d => h - ((d - yMin) / (yMax - yMin)) * h;
    // диагональ 1:1 (для transfer)
    ctx.strokeStyle = '#2a3244'; ctx.beginPath();
    ctx.moveTo(X(0), Y(a0)); ctx.lineTo(X(plotData.length - 1), Y(a1)); ctx.stroke();
    // кривая
    ctx.strokeStyle = '#4fc3f7'; ctx.lineWidth = 2; ctx.beginPath();
    plotData.forEach((d, i) => { const px = X(i), py = Y(Math.max(yMin, Math.min(yMax, d)));
      i ? ctx.lineTo(px, py) : ctx.moveTo(px, py); });
    ctx.stroke();
  };

  const drawMeter = () => {
    const { w, h, ctx } = canvasDpr(meterCv);
    ctx.clearRect(0, 0, w, h);
    ctx.fillStyle = '#0b0d12'; ctx.fillRect(0, 0, w, h);
    const frac = Math.max(0, Math.min(1, Math.abs(gr) / 60));
    const bh = (h - 4) * frac;
    ctx.fillStyle = frac > 0.66 ? '#ff5252' : (frac > 0.33 ? '#ffd54f' : '#3ddc84');
    ctx.fillRect(2, h - 2 - bh, w - 4, bh);
    ctx.strokeStyle = '#2a2a36'; ctx.strokeRect(1.5, 1.5, w - 3, h - 3);
    meterVal.textContent = gr.toFixed(1) + ' dB';
  };

  // ---- Огибающая (capture): история env/GR ядра ----
  let envData = [];
  const drawEnv = () => {
    const { w, h, ctx } = canvasDpr(envCv);
    ctx.clearRect(0, 0, w, h);
    ctx.fillStyle = '#0b0d12'; ctx.fillRect(0, 0, w, h);
    // Шкала dB: −60..+6 (env), сетка по 12 дБ.
    const top = 6, bot = -60;
    const Y = db => h - ((Math.max(bot, Math.min(top, db)) - bot) / (top - bot)) * h;
    ctx.strokeStyle = '#151a22'; ctx.lineWidth = 1;
    for (let db = bot; db <= top; db += 12) { const y = Y(db); ctx.beginPath(); ctx.moveTo(0, y); ctx.lineTo(w, y); ctx.stroke(); }
    if (!envData.length) return;
    const n = envData.length;
    const X = i => (i / (n - 1)) * w;
    ctx.beginPath();
    envData.forEach((d, i) => { const px = X(i), py = Y(d); i ? ctx.lineTo(px, py) : ctx.moveTo(px, py); });
    ctx.strokeStyle = '#3ddc84'; ctx.lineWidth = 1.6; ctx.stroke();
    ctx.lineTo(w, h); ctx.lineTo(0, h); ctx.closePath();
    ctx.fillStyle = 'rgba(61,220,132,0.10)'; ctx.fill();
  };

  // Загрузка описаний графиков (один раз), затем данных — поллинг.
  const loadPlots = async () => {
    try {
      const r = await api.slotPlots(kind, ch, slotIdx);
      const list = r?.plots || [];
      if (list.length) {
        plotMode = list[0];
        const d = await api.slotPlot(kind, ch, slotIdx, plotMode.index, plotMode.points || 256);
        plotData = d?.data || [];
        drawPlot();
      } else {
        drawPlot();
      }
    } catch { drawPlot(); }
  };

  let alive = true, tPlot = 0, tMeter = 0, tEnv = 0, wasConnected = false;
  const pollMeter = async () => {
    if (!alive) return;
    if (card.isConnected) wasConnected = true;
    else if (wasConnected) { alive = false; return; }
    try {
      const r = await api.slotMeters(kind, ch, slotIdx);
      const m = r?.meters || [];
      gr = m.length ? Math.min(0, m[0]) : 0;   // meter 0 = GR (dB, <=0)
      drawMeter();
    } catch { /* ignore */ }
    if (alive) tMeter = setTimeout(pollMeter, 90);
  };
  const pollEnv = async () => {
    if (!alive) return;
    if (card.isConnected) wasConnected = true;
    else if (wasConnected) { alive = false; return; }
    try {
      const r = await api.slotCapture(kind, ch, slotIdx, 512);
      if (r?.data?.length) { envData = r.data; drawEnv(); }
    } catch { /* нет capture — гейт без огибающей */ }
    if (alive) tEnv = setTimeout(pollEnv, 66);
  };
  const refreshPlotOnce = async () => {
    if (!alive || !plotMode) return;
    if (!card.isConnected && wasConnected) return;
    try {
      const d = await api.slotPlot(kind, ch, slotIdx, plotMode.index, plotMode.points || 256);
      if (d?.data?.length) { plotData = d.data; drawPlot(); }
    } catch { /* ignore */ }
  };
  const refreshPlot = async () => {
    if (!alive) return;
    if (card.isConnected) wasConnected = true;
    else if (wasConnected) { alive = false; return; }
    await refreshPlotOnce();
    if (alive) tPlot = setTimeout(refreshPlot, 500);
  };

  loadPlots();
  drawMeter();
  drawEnv();
  tMeter = setTimeout(pollMeter, 30);
  tEnv   = setTimeout(pollEnv, 30);
  tPlot  = setTimeout(refreshPlot, 30);

  const origRemove = card.remove.bind(card);
  card.remove = () => { alive = false; clearTimeout(tMeter); clearTimeout(tEnv); clearTimeout(tPlot); origRemove(); };
  return card;
}
