/* ==========================================================================
   MIX.G — UI нативного плагина Dragonfly Hall Reverb (тип "dfhall").

   Повторяет раскладку оригинала (Dragonfly Reverb Hall):
     * слева — три вертикальных слайдера: Dry / Early / Late (уровни, %);
     * центр — сетка ручек 6×3 как в оригинале:
         ряд0:            [Diffuse][Modulation][Spin][Wander]
         ряд1: [Size][Width]      [HighCut][HighXover][HighMult]
         ряд2: [Predelay][Decay]  [LowCut][LowXover][LowMult]
   Форматы значений — как в оригинале (%3.0f m, %2.1f s, ...).
   ========================================================================== */

import { el, makeKnob, KNOB_SIZE } from './native-controls.js';

// Индексы параметров (совпадают с dfhall::Param).
const P = {
  DRY: 0, EARLY: 1, LATE: 2, SIZE: 3, WIDTH: 4, PREDELAY: 5, DIFFUSE: 6,
  LOW_CUT: 7, LOW_XOVER: 8, LOW_MULT: 9, HIGH_CUT: 10, HIGH_XOVER: 11,
  HIGH_MULT: 12, SPIN: 13, WANDER: 14, DECAY: 15, EARLY_SEND: 16, MODULATION: 17,
};

// Как в оригинале UI.cpp (createLabelledKnob format).
const KNOBS = [
  // [заголовок, индекс параметра, формат(v)→строка, row, col]
  ['Diffuse',    P.DIFFUSE,    v => `${v.toFixed(0)}%`,     0, 2],
  ['Modulation', P.MODULATION, v => `${v.toFixed(0)}%`,     0, 3],
  ['Spin',       P.SPIN,       v => `${v.toFixed(2)} Hz`,   0, 4],
  ['Wander',     P.WANDER,     v => `${v.toFixed(1)} ms`,   0, 5],
  ['Size',       P.SIZE,       v => `${v.toFixed(0)} m`,    1, 0],
  ['Width',      P.WIDTH,      v => `${v.toFixed(0)}%`,     1, 1],
  ['High Cut',   P.HIGH_CUT,   v => `${v.toFixed(0)} Hz`,   1, 3],
  ['High Cross', P.HIGH_XOVER, v => `${v.toFixed(0)} Hz`,   1, 4],
  ['High Mult',  P.HIGH_MULT,  v => `${v.toFixed(1)} X`,    1, 5],
  ['Predelay',   P.PREDELAY,   v => `${v.toFixed(0)} ms`,   2, 0],
  ['Decay',      P.DECAY,      v => `${v.toFixed(1)} s`,    2, 1],
  ['Low Cut',    P.LOW_CUT,    v => `${v.toFixed(0)} Hz`,   2, 3],
  ['Low Cross',  P.LOW_XOVER,  v => `${v.toFixed(0)} Hz`,   2, 4],
  ['Low Mult',   P.LOW_MULT,   v => `${v.toFixed(1)} X`,    2, 5],
];

const SLIDERS = [
  ['Dry',   P.DRY],
  ['Early', P.EARLY],
  ['Late',  P.LATE],
];

export function renderDragonfly({ params, setParam, onBypass, bypass, kind, ch, slotIdx,
                                  label = 'Dragonfly Reverb' }) {
  const val = (i) => { const p = params[i]; return p && Number.isFinite(p.value) ? p.value : (p?.def ?? 0); };
  const prm = (i) => params[i] || { min: 0, max: 100 };
  const setP = (i, v) => { setParam(i, v); if (params[i]) params[i].value = v; };

  const card = el('div', 'slot-card df-card' + (bypass ? ' bypassed' : ''));

  // ---- шапка ----
  const head = el('div', 'slot-head');
  const brand = el('span', 'df-brand', '● Dragonfly');
  const name = el('span', 'slot-name', label);
  const tag = el('span', 'slot-tag', 'нативный');
  const bypassBtn = el('button', 'slot-bypass' + (bypass ? ' on' : ''), 'BYPASS');
  bypassBtn.addEventListener('click', () => onBypass?.(!card.classList.contains('bypassed')));
  head.append(brand, name, tag, bypassBtn);
  card.append(head);

  // ---- тело: [слайдеры] [сетка ручек] ----
  const body = el('div', 'df-body');

  // Три вертикальных слайдера (Dry/Early/Late).
  const slidersCol = el('div', 'df-sliders');
  SLIDERS.forEach(([lbl, idx]) => {
    const wrap = el('div', 'df-slider-wrap');
    const track = el('div', 'df-slider-track');
    const fill = el('div', 'df-slider-fill');
    const thumb = el('div', 'df-slider-thumb');
    track.append(fill, thumb);
    const min = prm(idx).min ?? 0, max = prm(idx).max ?? 100;
    let v = val(idx);
    const render = () => {
      const f = (v - min) / (max - min);
      fill.style.height = (f * 100) + '%';
      thumb.style.bottom = 'calc(' + (f * 100) + '% - 6px)';
    };
    render();
    const hint = () => `${lbl}: ${v.toFixed(0)}%`;
    const emit = (show) => document.dispatchEvent(new CustomEvent('mixg-hint', { detail: { text: show ? hint() : '' } }));
    track.addEventListener('pointerenter', () => emit(true));
    let drag = null;
    const apply = (y) => {
      const r = track.getBoundingClientRect();
      const f = Math.max(0, Math.min(1, 1 - (y - r.top) / r.height));
      v = Math.round(min + f * (max - min));
      render(); setP(idx, v); emit(true);
    };
    const onMove = (e) => { if (drag !== null && e.pointerId === drag) apply(e.clientY); };
    const onUp = () => { if (drag === null) return; drag = null; window.removeEventListener('pointermove', onMove); window.removeEventListener('pointerup', onUp); emit(false); };
    track.addEventListener('pointerdown', (e) => { e.preventDefault(); drag = e.pointerId; apply(e.clientY); window.addEventListener('pointermove', onMove); window.addEventListener('pointerup', onUp); });
    wrap.append(track, el('div', 'df-slider-cap', lbl));
    slidersCol.append(wrap);
  });
  body.append(slidersCol);

  // Сетка ручек 6×3 (позиции — как в оригинале).
  const grid = el('div', 'df-grid');
  // Заголовки-группы как в оригинале («Early reflections» / «Late reverb» опускаем —
  // оригинал группирует визуально, мы сохраняем порядок колонок).
  KNOBS.forEach(([lbl, idx, fmt, row, col]) => {
    const p = prm(idx);
    const k = makeKnob({
      min: p.min, max: p.max, value: val(idx),
      label: lbl, unit: '', size: KNOB_SIZE,
      log: !!(p.log && p.min > 0),
      hint: p.desc || '',
      format: fmt,
      onChange: (nv) => setP(idx, nv),
    });
    k.style.gridRow = (row + 1);
    k.style.gridColumn = (col + 1);
    grid.append(k);
  });
  body.append(grid);
  card.append(body);

  return card;
}

/* Универсальный UI для остальных Dragonfly (Room/Early/Plate): ручки по
   всем параметрам ядра, в порядке описания (имя/единица/подсказка из
   /api/slot/params). Параметры с kind=choice и малый диапазон — select. */
export function renderDragonflyGeneric({ params, setParam, onBypass, bypass, label = 'Dragonfly' }) {
  const val = (i) => { const p = params[i]; return p && Number.isFinite(p.value) ? p.value : (p?.def ?? 0); };
  const setP = (i, v) => { setParam(i, v); if (params[i]) params[i].value = v; };

  const card = el('div', 'slot-card df-card' );
  if (bypass) card.classList.add('bypassed');
  const head = el('div', 'slot-head');
  head.append(el('span', 'df-brand', '● Dragonfly'), el('span', 'slot-name', label),
              el('span', 'slot-tag', 'нативный'));
  const bypassBtn = el('button', 'slot-bypass' + (bypass ? ' on' : ''), 'BYPASS');
  bypassBtn.addEventListener('click', () => onBypass?.(!card.classList.contains('bypassed')));
  head.append(bypassBtn);
  card.append(head);

  const grid = el('div', 'df-grid df-grid-generic');
  params.forEach((p, i) => {
    const nm = (p.name || '').toLowerCase();
    if (nm.includes('visibility') || nm.includes('bypass')) return;
    const labelTxt = (p.name || '').replace(/_/g, ' ').replace(/\b\w/g, c => c.toUpperCase());
    const fmt = (x) => {
      const s = Math.abs(x) >= 100 ? x.toFixed(0) : Math.abs(x) >= 10 ? x.toFixed(1) : x.toFixed(2);
      return s + (p.unit ? ' ' + p.unit : '');
    };
    // выбор из малого числа значений (algorithm/program) — селектором
    if (p.kind === 1 && (p.max - p.min) <= 8) {
      const col = el('div', 'df-choice');
      col.append(el('div', 'df-choice-cap', labelTxt));
      const sel = el('select', 'lsp-eq-type');
      for (let k = Math.round(p.min); k <= Math.round(p.max); ++k) {
        const o = el('option', '', String(k)); o.value = String(k); sel.append(o);
      }
      sel.value = String(Math.round(val(i)));
      sel.addEventListener('change', () => setP(i, Number(sel.value)));
      col.append(sel);
      grid.append(col);
      return;
    }
    grid.append(makeKnob({
      min: p.min, max: p.max, value: val(i), label: labelTxt, unit: '', size: KNOB_SIZE,
      log: !!(p.log && p.min > 0), hint: p.desc || '', format: fmt,
      onChange: (v) => setP(i, v),
    }));
  });
  card.append(grid);
  return card;
}
