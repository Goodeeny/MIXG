/* ==========================================================================
   MIX.G — окно настроек (Settings).

   Разделено по смыслу, а не по удобству кода:
     AUDIO — всё про звуковой движок: устройство, частота, блок, запуск/стоп.
             Раньше ПУСК/СТОП висели в верхней строке рядом с режимами и
             путались с ними: это управление железом, а не навигация.
     SHOW  — всё про сессию: сохранить/сохранить как, открыть, удалить.
             Сессия = звук + раскладка; здесь же список с датами и размерами.

   Окно модальное и самодостаточное: не знает ни про движок, ни про раскладку,
   только вызывает переданные колбэки.
   ========================================================================== */

const el = (tag, cls, html) => {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  if (html != null) e.innerHTML = html;
  return e;
};

const fmtSize = b => !b ? '' : b < 1024 ? `${b} B`
  : b < 1048576 ? `${(b / 1024).toFixed(1)} KB` : `${(b / 1048576).toFixed(1)} MB`;

const fmtDate = s => {
  if (!s) return '';
  const d = new Date(s * 1000);
  const p = n => String(n).padStart(2, '0');
  return `${p(d.getDate())}.${p(d.getMonth() + 1)} ${p(d.getHours())}:${p(d.getMinutes())}`;
};

/**
 * @param {object} opts
 * @param {'audio'|'show'} opts.tab
 * @param {object} opts.audio  { devices, current, running, status,
 *                               onStart(cfg), onStop() }
 * @param {object} opts.sessions { list, current,
 *                               onSave(name), onLoad(name), onRemove(name) }
 */
export function showSettings({ tab = 'show', audio = {}, sessions = {}, meter = null }) {
  const backdrop = el('div', 'pk-backdrop');
  const dlg = el('div', 'pk-dialog st-dialog');

  const head = el('div', 'pk-head');
  head.append(el('div', 'pk-title', 'Settings'));
  const closeBtn = el('button', 'pk-close', '×');
  head.appendChild(closeBtn);

  // ---- вкладки ----
  const tabs = el('div', 'st-tabs');
  const panes = el('div', 'st-panes');
  const err = el('div', 'pk-error');

  let active = tab;

  const setTab = t => {
    active = t;
    tabs.querySelectorAll('.st-tab').forEach(b =>
      b.classList.toggle('active', b.dataset.tab === t));
    panes.querySelectorAll('.st-pane').forEach(p =>
      p.classList.toggle('active', p.dataset.pane === t));
    err.textContent = '';
  };

  [['audio', 'Audio'], ['show', 'Show']].forEach(([id, label]) => {
    const b = el('button', 'st-tab' + (id === tab ? ' active' : ''), label);
    b.dataset.tab = id;
    b.addEventListener('click', () => setTab(id));
    tabs.appendChild(b);
  });

  /* ======================= ВКЛАДКА AUDIO ======================= */
  const audioPane = el('div', 'st-pane', '');
  audioPane.dataset.pane = 'audio';

  const devs = Array.isArray(audio.devices) ? audio.devices : [];
  const cur = audio.current || {};

  const field = (label, node) => {
    const w = el('label', 'st-field');
    w.append(el('span', 'cfg-label', label), node);
    return w;
  };

  const mkSelect = (list, value, { allowEmpty, emptyLabel = '— none —' } = {}) => {
    const sel = el('select', 'cfg-select sd-select');
    if (allowEmpty) {
      const o = el('option', null, emptyLabel);
      o.value = '';
      if (!value) o.selected = true;
      sel.appendChild(o);
    }
    for (const d of list) {
      const o = el('option', null, d);
      o.value = d;
      if (d === value) o.selected = true;
      sel.appendChild(o);
    }
    return sel;
  };

  const inSel  = mkSelect(devs, cur.in ?? '', { allowEmpty: true });
  const outSel = mkSelect(devs, cur.out ?? 'default');

  const rate = el('input', 'cfg-input');
  rate.type = 'number';
  rate.value = String(cur.rate ?? 48000);

  const period = el('select', 'cfg-select sd-select');
  [[32, '32 — minimum latency'], [64, '64 — stage'],
   [96, '96 — weak USB'], [128, '128 — recording'],
   [256, '256 — max stability'], [512, '512 — overhead'],
   [1024, '1024 — card plug layer']].forEach(([v, l]) => {
    const o = el('option', null, l);
    o.value = String(v);
    if (v === (cur.period ?? 64)) o.selected = true;
    period.appendChild(o);
  });

  // Каналы входа/выхода. XR18 — 18×18; покрываем многоканальные интерфейсы.
  const inCh = el('select', 'cfg-select sd-select');
  const outCh = el('select', 'cfg-select sd-select');
  for (const v of [2, 4, 6, 8, 12, 16, 18, 24, 32]) {
    const oi = el('option', null, String(v)); oi.value = String(v);
    if (v === (cur.inCh ?? 2)) oi.selected = true;
    inCh.appendChild(oi);
    const oo = el('option', null, String(v)); oo.value = String(v);
    if (v === (cur.outCh ?? 2)) oo.selected = true;
    outCh.appendChild(oo);
  }

  const grid = el('div', 'st-grid');
  grid.append(field('Input', inSel), field('Output', outSel),
              field('Rate, Hz', rate), field('Buffer, samples', period),
              field('Inputs', inCh), field('Outputs', outCh));

  const statusLine = el('div', 'st-status');
  const refreshStatus = () => {
    const s = audio.status;
    statusLine.textContent = audio.running && s
      ? `Engine running · ${s.rate} Hz · buffer ${s.period} · ${s.dsp_load_pct?.toFixed(1) ?? '?'}% · xrun ${s.xruns ?? 0}`
      : 'Engine stopped';
    statusLine.classList.toggle('on', !!audio.running);
  };

  const btnRow = el('div', 'st-actions');
  const startBtn = el('button', 'btn-start', 'Start');
  const stopBtn  = el('button', 'btn-editor', 'Stop');
  btnRow.append(stopBtn, startBtn);

  startBtn.addEventListener('click', async () => {
    startBtn.disabled = true;
    err.textContent = '';
    try {
      await audio.onStart?.({
        transport: 'alsa',
        in_device: inSel.value,
        out_device: outSel.value,
        rate: Number(rate.value) || 48000,
        period: Number(period.value) || 64,
        in_ch: Number(inCh.value) || 2,
        out_ch: Number(outCh.value) || 2
      });
      closeAll();
    } catch (e) {
      err.textContent = e?.message || String(e);
      startBtn.disabled = false;
    }
  });
  stopBtn.addEventListener('click', async () => {
    try { await audio.onStop?.(); refreshStatus(); }
    catch (e) { err.textContent = e?.message || String(e); }
  });

  audioPane.append(grid, el('div', 'sd-hint',
    'Input and output may be different devices. Rate must match the ' +
    'hardware rate — no resampling is performed.'), statusLine, btnRow);

  /* ======================= ВКЛАДКА SHOW ======================= */
  const showPane = el('div', 'st-pane', '');
  showPane.dataset.pane = 'show';

  // Поле имени + Сохранить / Сохранить как
  const nameInput = el('input', 'cfg-input');
  nameInput.value = sessions.current || 'default';
  nameInput.spellcheck = false;

  const saveRow = el('div', 'st-actions');
  const saveBtn = el('button', 'btn-start', 'Save');
  const saveAsBtn = el('button', 'btn-editor', 'Save as…');
  saveRow.append(saveAsBtn, saveBtn);

  const doSave = async (name) => {
    err.textContent = '';
    try {
      await sessions.onSave?.(name);
      await reload();
    } catch (e) { err.textContent = e?.message || String(e); }
  };
  saveBtn.addEventListener('click', () => doSave(nameInput.value.trim() || 'default'));
  saveAsBtn.addEventListener('click', () => {
    // «Сохранить как» — то же поле, но с предложением нового имени.
    nameInput.value = '';
    nameInput.placeholder = 'New session name…';
    nameInput.focus();
  });

  const listWrap = el('div', 'st-list');

  const reload = async () => {
    listWrap.innerHTML = '';
    let items = [];
    try { items = await sessions.list?.() || []; }
    catch (e) { err.textContent = e?.message || String(e); return; }

    if (!items.length) {
      listWrap.appendChild(el('div', 'clap-loading', 'No saved sessions'));
      return;
    }
    for (const it of items) {
      const row = el('div', 'st-item' + (it.name === sessions.current ? ' cur' : ''));
      const main = el('div', 'st-item-main');
      main.append(
        el('span', 'st-item-name', it.name),
        el('span', 'st-item-meta',
           [fmtDate(it.modified), fmtSize(it.size)].filter(Boolean).join(' · '))
      );
      const acts = el('div', 'st-item-acts');
      const open = el('button', 'st-act', 'Open');
      const del  = el('button', 'st-act danger', 'Delete');

      open.addEventListener('click', async () => {
        err.textContent = '';
        try {
          await sessions.onLoad?.(it.name);
          closeAll();
        } catch (e) { err.textContent = e?.message || String(e); }
      });

      // Удаление — с подтверждением вторым нажатием, без «модалок поверх
      // модалок»: кнопка сама сообщает, что ждёт подтверждения.
      let armed = false;
      del.addEventListener('click', async () => {
        if (!armed) {
          armed = true;
          del.textContent = 'Sure?';
          setTimeout(() => { if (del.isConnected) { armed = false; del.textContent = 'Delete'; } }, 3000);
          return;
        }
        try {
          await sessions.onRemove?.(it.name);
          await reload();
        } catch (e) { err.textContent = e?.message || String(e); }
      });

      acts.append(open, del);
      row.append(main, acts);
      listWrap.appendChild(row);
    }
  };

  showPane.append(
    el('div', 'st-section', 'Current session'),
    field('Name', nameInput),
    saveRow,
    el('div', 'st-section', 'Saved sessions'),
    listWrap
  );

  // Частота обновления индикаторов (≤ 20 Гц). Сохраняется сразу в localStorage.
  if (meter) {
    const hz = el('select', 'cfg-select sd-select');
    for (const v of [20, 15, 12, 10, 5]) {
      const o = el('option', null, v + ' Hz'); o.value = String(v);
      if (v === meter.getHz()) o.selected = true;
      hz.appendChild(o);
    }
    hz.addEventListener('change', () => meter.setHz(Number(hz.value)));
    showPane.append(el('div', 'st-section', 'Indicators'),
                     field('Refresh rate', hz));
  }

  panes.append(audioPane, showPane);
  dlg.append(head, tabs, panes, err, el('div', 'st-foot'));
  backdrop.appendChild(dlg);

  /* ======================= Общее ======================= */
  const closeAll = () => {
    backdrop.remove();
    document.removeEventListener('keydown', onKey);
  };
  const onKey = e => {
    if (e.key === 'Escape') closeAll();
    if (e.key === 'Enter' && active === 'show' && document.activeElement === nameInput) {
      doSave(nameInput.value.trim() || 'default');
    }
  };

  closeBtn.addEventListener('click', closeAll);
  backdrop.addEventListener('pointerdown', e => { if (e.target === backdrop) closeAll(); });
  document.addEventListener('keydown', onKey);

  refreshStatus();
  reload();
  setTab(tab);
  document.body.appendChild(backdrop);
  return { close: closeAll };
}
