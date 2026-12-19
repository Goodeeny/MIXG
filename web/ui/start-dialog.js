/* ==========================================================================
   MIX.G — диалог запуска движка.

   Причина существования: устройство задаётся при открытии PCM, и раньше его
   можно было указать только флагом в терминале. Для живой работы это
   неприемлемо: звукорежиссёр должен выбрать вход/выход и частоту на месте.

   Вход и выход могут быть РАЗНЫМИ устройствами (in на одной карте, out на
   другой) — это поддержано движком и нужно на сцене.
   ========================================================================== */

const el = (tag, cls, html) => {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  if (html != null) e.innerHTML = html;
  return e;
};

// Частые варианты; поле редактируемое — можно вписать своё.
const RATES = [44100, 48000, 88200, 96000, 192000];
const PERIODS = [
  [32, '32 — минимальная задержка'],
  [48, '48 — быстрый (планшет)'],
  [64, '64 — сцена (по умолчанию)'],
  [96, '96 — устойчиво на слабых USB'],
  [128, '128 — запись'],
  [256, '256 — максимум стабильности'],
  [512, '512 — офис/оверхед'],
  [1024, '1024 — plug-слой карты']
];

/**
 * @param {object} opts
 * @param {string[]} opts.devices   список из /api/devices
 * @param {object} opts.current     {in, out, rate, period} текущие значения
 * @param {(cfg) => Promise<void>} opts.onStart
 */
export function showStartDialog({ devices, current, onStart }) {
  const list = Array.isArray(devices) ? devices : [];
  const backdrop = el('div', 'pk-backdrop');
  const dlg = el('div', 'pk-dialog sd-dialog');

  const head = el('div', 'pk-head');
  head.append(el('div', 'pk-title', 'Запуск движка'), el('div', 'pk-count', 'ALSA'));
  const close = el('button', 'pk-close', '×');
  head.appendChild(close);

  const body = el('div', 'sd-body');
  const err = el('div', 'pk-error');

  // Компактный фильтр: у ALSA бывает сотня имён, руками искать больно.
  const mkDeviceSelect = (label, list, value, { allowEmpty } = {}) => {
    const wrap = el('label', 'sd-field');
    wrap.appendChild(el('span', 'cfg-label', label));
    const sel = el('select', 'cfg-select sd-select');
    if (allowEmpty) {
      const none = el('option', null, '— нет —');
      none.value = '';
      sel.appendChild(none);
    }
    for (const d of list) {
      const o = el('option', null, d);
      o.value = d;
      if (d === value) o.selected = true;
      sel.appendChild(o);
    }
    wrap.appendChild(sel);
    return { wrap, sel };
  };

  const inSel  = mkDeviceSelect('Вход', list, current?.in ?? '', { allowEmpty: true });
  const outSel = mkDeviceSelect('Выход', list, current?.out ?? 'default');

  const row1 = el('div', 'sd-row');
  row1.append(inSel.wrap, outSel.wrap);

  // Частота и период
  const rateWrap = el('label', 'sd-field');
  rateWrap.appendChild(el('span', 'cfg-label', 'Частота, Гц'));
  const rate = el('input', 'cfg-input');
  rate.type = 'number';
  rate.value = String(current?.rate ?? 48000);
  rateWrap.appendChild(rate);

  const periodWrap = el('label', 'sd-field');
  periodWrap.appendChild(el('span', 'cfg-label', 'Блок, сэмплов'));
  const period = el('select', 'cfg-select sd-select');
  for (const [v, label] of PERIODS) {
    const o = el('option', null, label);
    o.value = String(v);
    if (v === (current?.period ?? 64)) o.selected = true;
    period.appendChild(o);
  }
  periodWrap.appendChild(period);

  const row2 = el('div', 'sd-row');
  row2.append(rateWrap, periodWrap);

  const hint = el('div', 'sd-hint',
    'Вход и выход могут быть разными: in с одной карты, out на другую. ' +
    'Частота должна совпадать с аппаратной — ресемплинг не выполняется.');

  const actions = el('div', 'sd-actions');
  const start = el('button', 'btn-start', 'Открыть устройство');
  const cancel = el('button', 'btn-editor', 'Отмена');
  actions.append(cancel, start);

  body.append(row1, row2, hint);
  dlg.append(head, body, err, actions);
  // Без этой строки создавался только затемняющий слой без самого диалога:
  // экран темнел, а внутри была пустота.
  backdrop.appendChild(dlg);

  const closeAll = () => { backdrop.remove(); document.removeEventListener('keydown', onKey); };
  let busy = false;
  const doStart = async () => {
    if (busy) return;
    busy = true;
    start.textContent = 'Открытие…';
    err.textContent = '';
    const cfg = {
      transport: 'alsa',
      in_device:  inSel.sel.value,
      out_device: outSel.sel.value,
      rate:  Number(rate.value) || 48000,
      period: Number(period.value) || 64
    };
    try {
      await onStart(cfg);
      closeAll();
    } catch (e) {
      err.textContent = e?.message || String(e);
      start.textContent = 'Попробовать снова';
      busy = false;
    }
  };

  const onKey = e => {
    if (e.key === 'Escape') closeAll();
    if (e.key === 'Enter') doStart();
  };

  start.addEventListener('click', doStart);
  cancel.addEventListener('click', closeAll);
  close.addEventListener('click', closeAll);
  backdrop.addEventListener('pointerdown', e => { if (e.target === backdrop) closeAll(); });
  document.addEventListener('keydown', onKey);

  document.body.appendChild(backdrop);
  outSel.sel.focus();
}
