/* ==========================================================================
   MIX.G — UI нативных LSP-плагинов (Gate/Compressor/Limiter/…).

   Повторяет характер LSP: сверху ТРИ панели в ряд — Time Graph (огибающая
   входа/выхода/GR за время), Transfer-кривая (Gating/Compression curve со
   шкалами dB), вертикальный GR-метр со шкалой; ниже — ручки, разбитые на
   секции по смыслу параметров (Sidechain · Gate/Compressor · Curve ·
   Hysteresis · Hold · Mix), как в LSP.

   Ручки — по РЕАЛЬНЫМ параметрам ядра (имена/диапазоны/log/unit из
   /api/slot/params). Графики: /api/slot/plot (transfer) + /api/slot/capture
   (история env), метр — /api/slot/meters.
   ========================================================================== */

import { el, makeKnob, canvasDpr, KNOB_SIZE } from './native-controls.js';
import { api, meterPollMs } from './api-client.js';

// Человечное имя из машинного ("attack_threshold" → "Attack Thr").
function niceName(n) {
  if (!n) return '';
  const t = String(n).replace(/_/g, ' ');
  return t.replace(/\b\w/g, c => c.toUpperCase());
}

/* Секции ручек по группам параметров. Порядок секций — как в LSP. */
const SECTIONS = [
  { id: 'sidechain', title: 'Sidechain', match: p => /^(sc_|sidechain|lookahead|reactivity|preamp)/i.test(p.name) },
  { id: 'main',      title: '',           match: p => /(threshold|attack|release|hold|ratio|knee|makeup|reduction|zone|hyst|boost|mode|curve|gain)/i.test(p.name) && !/^(sc_|sidechain)/i.test(p.name) },
  { id: 'filters',   title: 'Filters',    match: p => /^(lp_|hp_|filter)/i.test(p.name) },
  { id: 'mix',       title: 'Mix',        match: p => /^(dry|wet|input_gain|output_gain|out)/i.test(p.name) },
];
function sectionOf(p) {
  for (const s of SECTIONS) if (s.match(p)) return s.id;
  return 'main';
}

export function renderLsp({ params, setParam, onBypass, bypass, kind, ch, slotIdx, host,
                            label = 'LSP', type = '' }) {
  const prm = (i) => params[i] || { min: 0, max: 1, def: 0, value: 0 };
  const val = (i) => { const p = params[i]; return p && Number.isFinite(p.value) ? p.value : (p?.def ?? 0); };
  // Перерисовка кривой при изменении параметра — throttle (50 мс trailing).
  let plotKickTimer = 0, plotKickLast = 0;
  const kickPlot = () => {
    if (plotKickTimer) return;
    const now = performance.now();
    const wait = Math.max(0, 50 - (now - plotKickLast));
    plotKickTimer = setTimeout(() => { plotKickTimer = 0; plotKickLast = performance.now(); refreshPlotOnce(); }, wait);
  };
  const setP = (i, v) => { setParam(i, v); if (params[i]) params[i].value = v; kickPlot(); };

  const card = el('div', 'slot-card lsp-card' + (bypass ? ' bypassed' : ''));
  // Шапка: бренд + имя + bypass.
  const head = el('div', 'slot-head');
  const brand = el('span', 'lsp-brand', type.startsWith('calf') ? '◈ Calf' : '◈ LSP');
  const name = el('span', 'slot-name', label);
  const tag = el('span', 'slot-tag', 'native');
  const bypassBtn = el('button', 'slot-bypass' + (bypass ? ' on' : ''), 'BYPASS');
  bypassBtn.addEventListener('click', () => onBypass?.(!card.classList.contains('bypassed')));
  head.append(brand, name, tag, bypassBtn);
  card.append(head);

  // ---- Крупная графическая зона в стиле LSP: Time Graph | Curve | GR ----
  const main = el('div', 'lsp-main');

  // 1) Time Graph: огибающая (оверлей env/GR) + шкала dB слева, время снизу.
  const envBox = el('div', 'lsp-env');
  const envCv = el('canvas', 'lsp-env-cv');
  envBox.append(el('div', 'lsp-env-cap', 'TIME GRAPH'), envCv);

  // 2) Transfer curve: X = вход dB, Y = выход dB; диагональ 1:1 + кривая + оси.
  const plotBox = el('div', 'lsp-plot');
  const plotCv = el('canvas', 'lsp-plot-cv');
  plotBox.append(el('div', 'lsp-plot-cap', 'TRANSFER'), plotCv);

  // 3) GR-метр: вертикальная шкала 0…−60 дБ + значение.
  const meterBox = el('div', 'lsp-meter');
  const meterCv = el('canvas', 'lsp-meter-cv');
  const meterVal = el('div', 'lsp-meter-val', '0.0 dB');
  meterBox.append(el('div', 'lsp-meter-cap', 'GR'), meterCv, meterVal);

  main.append(envBox, plotBox, meterBox);
  card.append(main);

  // ---- Ручки по секциям ----
  const sects = new Map();        // id → { box, grid }
  const getSect = (id, title) => {
    let s = sects.get(id);
    if (!s) {
      const box = el('div', 'lsp-sect');
      if (title) box.append(el('div', 'lsp-sect-cap', title));
      const grid = el('div', 'lsp-knobs');
      box.append(grid);
      s = { box, grid };
      sects.set(id, s);
    }
    return s;
  };
  const knobs = [];
  params.forEach((p, i) => {
    const nm = (p.name || '').toLowerCase();
    if (nm.includes('visibility') || nm.includes('clear graph') || nm.includes('bypass')) return;
    const sid = sectionOf(p);
    const sec = getSect(sid, SECTIONS.find(x => x.id === sid)?.title || '');
    const k = makeKnob({
      min: p.min, max: p.max, value: val(i),
      label: niceName(p.name), unit: p.unit || '',
      log: !!(p.log && p.min > 0), size: KNOB_SIZE,
      hint: p.desc || '',
      onChange: (v) => setP(i, v),
    });
    if (p.kind === 1) k.setStep?.(1);
    knobs.push({ i, k, p });
    sec.grid.append(k);
  });
  // Порядок секций: Sidechain → main → filters → mix (как в LSP).
  const order = ['sidechain', 'main', 'filters', 'mix'];
  for (const id of order) { const s = sects.get(id); if (s) card.append(s.box); }
  for (const [id, s] of sects) if (!order.includes(id)) card.append(s.box);

  // ---- Графики/метр ----
  let plotMode = null;      // { index, kind, arg0, arg1 }
  let plotData = [];
  let gr = 0;

  // Оси/сетка Transfer: диапазон −60…0 дБ.
  const drawPlot = () => {
    const { w, h, ctx } = canvasDpr(plotCv);
    ctx.clearRect(0, 0, w, h);
    ctx.fillStyle = '#0b0d12'; ctx.fillRect(0, 0, w, h);
    const padL = 28, padB = 18, padT = 8, padR = 8;
    const x0 = padL, x1 = w - padR, y0 = padT, y1 = h - padB;
    const lo = -60, hi = 0;
    const X = d => x0 + ((d - lo) / (hi - lo)) * (x1 - x0);
    const Y = d => y1 - ((d - lo) / (hi - lo)) * (y1 - y0);
    // сетка
    ctx.strokeStyle = '#1e2430'; ctx.lineWidth = 1;
    ctx.fillStyle = '#5b6470'; ctx.font = '9px sans-serif';
    for (let d = lo; d <= hi; d += 12) {
      ctx.beginPath(); ctx.moveTo(x0, Y(d)); ctx.lineTo(x1, Y(d)); ctx.stroke();
      ctx.textAlign = 'right'; ctx.textBaseline = 'middle'; ctx.fillText(String(d), x0 - 4, Y(d));
      ctx.beginPath(); ctx.moveTo(X(d), y0); ctx.lineTo(X(d), y1); ctx.stroke();
      ctx.textAlign = 'center'; ctx.textBaseline = 'top'; ctx.fillText(String(d), X(d), y1 + 3);
    }
    // диагональ 1:1
    ctx.strokeStyle = '#2a3244'; ctx.beginPath();
    ctx.moveTo(X(lo), Y(lo)); ctx.lineTo(X(hi), Y(hi)); ctx.stroke();
    if (!plotData.length) return;
    // кривая transfer: вход (ло dB) → выход
    const n = plotData.length;
    ctx.strokeStyle = '#4fc3f7'; ctx.lineWidth = 2; ctx.beginPath();
    plotData.forEach((d, i) => {
      const inDb = lo + (hi - lo) * (i / (n - 1));
      const px = X(inDb), py = Y(Math.max(lo, Math.min(hi, d)));
      i ? ctx.lineTo(px, py) : ctx.moveTo(px, py);
    });
    ctx.stroke();
  };

  // Time Graph: история огибающей (env, dB) + горизонтальные линии порога.
  let envData = [];
  const drawEnv = () => {
    const { w, h, ctx } = canvasDpr(envCv);
    ctx.clearRect(0, 0, w, h);
    ctx.fillStyle = '#0b0d12'; ctx.fillRect(0, 0, w, h);
    const padL = 28, padB = 16, padT = 8, padR = 6;
    const x0 = padL, x1 = w - padR, y0 = padT, y1 = h - padB;
    const top = 6, bot = -60;
    const Y = db => y1 - ((Math.max(bot, Math.min(top, db)) - bot) / (top - bot)) * (y1 - y0);
    ctx.strokeStyle = '#151a22'; ctx.lineWidth = 1;
    ctx.fillStyle = '#5b6470'; ctx.font = '9px sans-serif'; ctx.textAlign = 'right'; ctx.textBaseline = 'middle';
    for (let db = bot; db <= top; db += 12) {
      const y = Y(db); ctx.beginPath(); ctx.moveTo(x0, y); ctx.lineTo(x1, y); ctx.stroke();
      ctx.fillText(String(db), x0 - 4, y);
    }
    if (!envData.length) return;
    const n = envData.length;
    const X = i => x0 + (i / Math.max(1, n - 1)) * (x1 - x0);
    ctx.beginPath();
    envData.forEach((d, i) => { const px = X(i), py = Y(d); i ? ctx.lineTo(px, py) : ctx.moveTo(px, py); });
    ctx.strokeStyle = '#3ddc84'; ctx.lineWidth = 1.6; ctx.stroke();
    ctx.lineTo(x1, y1); ctx.lineTo(x0, y1); ctx.closePath();
    ctx.fillStyle = 'rgba(61,220,132,0.10)'; ctx.fill();
  };

  // GR-метр: шкала 0…−60 дБ (сверху 0), заливка от низа.
  const drawMeter = () => {
    const { w, h, ctx } = canvasDpr(meterCv);
    ctx.clearRect(0, 0, w, h);
    ctx.fillStyle = '#0b0d12'; ctx.fillRect(0, 0, w, h);
    const padT = 6, padB = 14;
    const y0 = padT, y1 = h - padB;
    const frac = Math.max(0, Math.min(1, Math.abs(gr) / 60));
    // полоса сбоку, шкала слева
    const bx = 4, bw = w - 28;
    ctx.strokeStyle = '#1e2430'; ctx.strokeRect(bx + .5, y0 + .5, bw - 1, y1 - y0 - 1);
    const bh = (y1 - y0) * frac;
    ctx.fillStyle = frac > 0.66 ? '#ff5252' : (frac > 0.33 ? '#ffd54f' : '#3ddc84');
    ctx.fillRect(bx + 1, y0 + (y1 - y0) - bh, bw - 2, bh);
    ctx.fillStyle = '#5b6470'; ctx.font = '8px sans-serif'; ctx.textAlign = 'right'; ctx.textBaseline = 'middle';
    for (let i = 0; i <= 3; ++i) {
      const d = i * 20, y = y0 + (y1 - y0) * (d / 60);
      ctx.fillText('-' + d, w - 2, y);
    }
    meterVal.textContent = gr.toFixed(1) + ' dB';
  };

  // ---- Загрузка данных ----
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
  // Частота живых метрок/огибающей — та же, что у метрок в шапке
  // (meterPollMs = 1000/meterHz, по умолчанию 20 Гц).
  const pollMeter = async () => {
    if (!alive) return;
    if (card.isConnected) wasConnected = true;
    else if (wasConnected) { alive = false; return; }
    try {
      const r = await api.slotMeters(kind, ch, slotIdx);
      const m = r?.meters || [];
      gr = m.length ? Math.min(0, m[0]) : 0;
      drawMeter();
    } catch { /* ignore */ }
    if (alive) tMeter = setTimeout(pollMeter, meterPollMs());
  };
  const pollEnv = async () => {
    if (!alive) return;
    if (card.isConnected) wasConnected = true;
    else if (wasConnected) { alive = false; return; }
    try {
      const r = await api.slotCapture(kind, ch, slotIdx, 512);
      if (r?.data?.length) { envData = r.data; drawEnv(); }
    } catch { /* нет capture — ядро без огибающей */ }
    if (alive) tEnv = setTimeout(pollEnv, meterPollMs());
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
