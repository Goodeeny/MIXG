/* ==========================================================================
   MIX.G — общие IN/OUT метры для нативных ядер (ampsim / svtpreamp / ircab).

   Выглядят и работают как метры компрессора/гейта (native-comp.js):
     • вертикальные сегментные полосы (lspcomp-mbar / lspcomp-mseg);
     • единая шкала: 8 ячеек по 12 дБ от -inf до +24 (fracOfDb);
     • под полосой — значение в дБ;
     • опрос /api/slot/meters в такт метрам (meterPollMs = 1000/meterHz),
       как в компрессоре/гейте.

   Ядро отдаёт метры [0 input_level, 1 output_level] (дБ, <=0).
   ========================================================================== */

import { el } from './native-controls.js';
import { api, meterPollMs } from './api-client.js';

const CELLS = 8, CELL_DB = 12;
const clamp01 = (x) => Math.max(0, Math.min(1, x));
const fracOfDb = (d) => {
  if (!Number.isFinite(d)) d = -120;
  const pos = 1 + (d - (-60)) / CELL_DB;     // -inf(≤-72)→0, -60→1, 0→6, +24→8
  return clamp01(pos / CELLS);
};
const fmtDb = (v) => {
  if (!Number.isFinite(v) || v <= -100) return '-inf';
  return (v > 0 ? '+' : '') + v.toFixed(1);
};

/** Карточка-метр как в компрессоре: блок с заголовком + полоса сегментов + значение. */
export function mkLevelMeter(id, color) {
  const box = el('div', 'lspcomp-box meterbox');
  const cap = el('div', 'lspcomp-cap', id);
  if (color) cap.style.color = color;
  box.append(cap);
  const col = el('div', 'lspcomp-metercol');
  const bar = el('div', 'lspcomp-mbar');
  const val = el('div', 'lspcomp-val', '0.0');
  const segs = [];
  const n = 40;
  for (let i = 0; i < n; i++) {
    const s = document.createElement('i');
    s.className = 'lspcomp-mseg';
    bar.append(s);
    segs.push(s);
  }
  const setBars = (frac, c) => {
    for (let i = 0; i < n; i++) {
      const on = (i / n) < frac;
      segs[i].style.background = on ? c : '';
      segs[i].style.opacity = on ? '1' : '';
    }
  };
  col.append(bar, val);
  box.append(col);
  return { box, bar, val, setBars };
}

/**
 * Готовый узел «IN meter + OUT meter» с опросом /api/slot/meters в такт метрам.
 * card — карточка плагина (для проверки isConnected и снятия опроса при удалении).
 * Возвращает { host, stop } — host вставить в разметку, stop() при удалении.
 */
export function mountInOutMeters({ kind, ch, slotIdx, card, inColor = '#e25353', outColor = '#e25353',
                                  bare = false }) {
  const host = el('div', 'io-meters');
  const mIn = mkLevelMeter('IN', inColor);
  const mOut = mkLevelMeter('OUT', outColor);
  if (!bare) host.append(mIn.box, mOut.box);

  let alive = true, tTick = 0, wasConnected = false;
  const tick = async () => {
    if (!alive) return;
    if (card && card.isConnected) wasConnected = true;
    else if (card && wasConnected) { alive = false; return; }
    try {
      const r = await api.slotMeters(kind, ch, slotIdx);
      const m = r?.meters || [];
      const inL = typeof m[0] === 'number' ? m[0] : -120;
      const outL = typeof m[1] === 'number' ? m[1] : -120;
      mIn.val.textContent = fmtDb(inL);
      mOut.val.textContent = fmtDb(outL);
      mIn.setBars(fracOfDb(inL), inColor);
      mOut.setBars(fracOfDb(outL), outColor);
    } catch { /* ignore */ }
    if (alive) tTick = setTimeout(tick, meterPollMs());
  };
  tTick = setTimeout(tick, 30);

  const stop = () => { alive = false; clearTimeout(tTick); };
  // bare=true — карточки возвращаются отдельно (встают в сетку lspcomp-top)
  // и host НЕ используется; иначе host — контейнер с двумя метрами.
  return { host, in: mIn, out: mOut, stop };
}
