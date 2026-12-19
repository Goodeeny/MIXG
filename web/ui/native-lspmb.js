/* ==========================================================================
   MIX.G — UI нативного LSP Multiband Compressor (тип "lspmbcomp").

   Три полосы (Low/Mid/High): у каждой порог/ratio/атака/релиз/makeup и
   вертикальный GR-метр. Сверху — схема разбиения по частотам (две частоты
   раздела). Снизу — глобальные input/output/dry/wet.
   Индексы: band(b,f)=b*5+f для [thr,ratio,attack,release,makeup];
   xover_low=15, xover_high=16, input=17, output=18, dry=19, wet=20.
   ========================================================================== */

import { el, makeKnob, canvasDpr, startSlotMeters, KNOB_SIZE } from './native-controls.js';

const NB = 3;
const F = { THR: 0, RATIO: 1, ATK: 2, REL: 3, MAKEUP: 4 };
const band = (b, f) => b * 5 + f;
const PARAM = { XLR: 15, XHR: 16, IN: 17, OUT: 18, DRY: 19, WET: 20, SIDECHAIN: 21 };

const BAND_NAMES = ['Low', 'Mid', 'High'];
const BAND_COLORS = ['#4fc3f7', '#3ddc84', '#ffd54f'];

export function renderLspMb({ params, setParam, onBypass, bypass, kind, ch, slotIdx, label }) {
  const val = (i) => { const p = params[i]; return p && Number.isFinite(p.value) ? p.value : (p?.def ?? 0); };
  const prm = (i) => params[i] || { min: 0, max: 100 };
  const setP = (i, v) => { setParam(i, v); if (params[i]) params[i].value = v; };

  const card = el('div', 'slot-card lsp-card lsp-mb' + (bypass ? ' bypassed' : ''));

  // шапка
  const head = el('div', 'slot-head');
  const brand = el('span', 'lsp-brand', '◈ LSP');
  const name = el('span', 'slot-name', label || 'LSP Multiband Comp');
  const tag = el('span', 'slot-tag', 'нативный');
  const bypassBtn = el('button', 'slot-bypass' + (bypass ? ' on' : ''), 'BYPASS');
  bypassBtn.addEventListener('click', () => onBypass?.(!card.classList.contains('bypassed')));
  head.append(brand, name, tag, bypassBtn);
  card.append(head);

  // схема разбиения (показывает, где режутся полосы)
  const splitBox = el('div', 'lsp-mb-split');
  const splitCv = el('canvas', 'lsp-mb-split-cv');
  splitBox.append(splitCv);
  card.append(splitBox);

  // 3 колонки полос
  const bandsWrap = el('div', 'lsp-mb-bands');
  const grMeters = [];
  for (let b = 0; b < NB; ++b) {
    const col = el('div', 'lsp-mb-bandcol');
    const title = el('div', 'lsp-mb-bandtitle', BAND_NAMES[b]);
    title.style.color = BAND_COLORS[b];

    const row = el('div', 'lsp-mb-knobs');
    const mk = (field, lbl, unit, format) => {
      const i = band(b, field);
      const p = prm(i);
      return makeKnob({
        min: p.min, max: p.max, value: val(i),
        label: lbl, unit, size: KNOB_SIZE,
        log: !!(p.log && p.min > 0),
        hint: p.desc || '',
        format: format || null,
        onChange: (v) => setP(i, v),
      });
    };
    row.append(
      mk(F.THR, 'Thr', 'dB'),
      mk(F.RATIO, 'Ratio', ':1', (v) => v.toFixed(1)),
      mk(F.ATK, 'Atk', 'ms'),
      mk(F.REL, 'Rel', 'ms'),
      mk(F.MAKEUP, 'Gain', 'dB'),
    );

    // GR-метр полосы
    const meter = el('div', 'lsp-mb-grmeter');
    const meterFill = el('div', 'lsp-mb-grfill');
    meterFill.style.background = BAND_COLORS[b];
    meter.append(meterFill);
    const meterVal = el('div', 'lsp-mb-grval', '0 dB');

    col.append(title, row, el('div', 'lsp-mb-grcap', 'GR'), meter, meterVal);
    bandsWrap.append(col);
    grMeters.push({ fill: meterFill, val: meterVal });
  }
  card.append(bandsWrap);

  // глобальные (input/output/dry/wet) + crossover
  const globals = el('div', 'lsp-mb-globals');
  const mkG = (i, lbl, unit) => makeKnob({
    min: prm(i).min, max: prm(i).max, value: val(i), label: lbl, unit, size: KNOB_SIZE,
    log: !!(prm(i).log && prm(i).min > 0), hint: prm(i).desc || '',
    onChange: (v) => setP(i, v),
  });
  globals.append(
    mkG(PARAM.XLR, 'Lo Xover', 'Hz'),
    mkG(PARAM.XHR, 'Hi Xover', 'Hz'),
    mkG(PARAM.IN, 'In', 'dB'),
    mkG(PARAM.OUT, 'Out', 'dB'),
    mkG(PARAM.DRY, 'Dry', 'dB'),
    mkG(PARAM.WET, 'Wet', 'dB'),
  );
  card.append(globals);

  // Тумблер детектора по внешнему ключу (сайдчейн).
  const scOn = (val(PARAM.SIDECHAIN) || 0) > 0.5;
  const scBtn = el('button', 'lsp-sc-toggle' + (scOn ? ' on' : ''), 'SIDECHAIN SC');
  scBtn.title = 'Детектор по внешнему ключу (выбери источник ниже)';
  scBtn.addEventListener('click', () => {
    const on = !(val(PARAM.SIDECHAIN) > 0.5);
    setP(PARAM.SIDECHAIN, on ? 1 : 0);
    scBtn.classList.toggle('on', on);
  });
  const scRow = el('div', 'lsp-mb-scrow');
  scRow.append(scBtn);
  card.append(scRow);

  // ---- схема разбиения ----
  const drawSplit = () => {
    const { w, h, ctx } = canvasDpr(splitCv);
    ctx.clearRect(0, 0, w, h);
    ctx.fillStyle = '#0b0d12'; ctx.fillRect(0, 0, w, h);
    const f0 = 20, f1 = 20000;
    const X = f => ((Math.log(f / f0) / Math.log(f1 / f0)) * w);
    const xl = val(PARAM.XLR), xh = val(PARAM.XHR);
    // полосы
    const rects = [[f0, xl], [xl, xh], [xh, f1]];
    rects.forEach(([a, z], i) => {
      ctx.fillStyle = BAND_COLORS[i] + '33';
      const xa = X(a), xz = X(z);
      ctx.fillRect(xa, 0, xz - xa, h);
      ctx.strokeStyle = BAND_COLORS[i] + 'aa'; ctx.lineWidth = 1;
      ctx.strokeRect(xa + 0.5, 0.5, xz - xa - 1, h - 1);
    });
    ctx.fillStyle = '#5b606a'; ctx.font = '9px ui-monospace,monospace'; ctx.textAlign = 'center';
    [100, 1000, 10000].forEach(f => ctx.fillText(f >= 1000 ? (f/1000)+'k' : String(f), X(f), h - 3));
  };
  drawSplit();

  // ---- GR-метры ----
  let alive = true, wasConnected = false;
  const stopMeters = startSlotMeters(kind, ch, slotIdx, card, (m) => {
    for (let b = 0; b < NB; ++b) {
      const gr = Math.max(-60, Math.min(0, m[b] ?? 0));   // dB <=0
      const frac = Math.abs(gr) / 60;
      grMeters[b].fill.style.height = (frac * 100) + '%';
      grMeters[b].val.textContent = gr.toFixed(1) + ' dB';
    }
  }, 80);

  card.remove = ((orig) => function () {
    alive = false; stopMeters && stopMeters(); orig && orig();
  })(card.remove.bind(card));
  return card;
}
