/* ==========================================================================
   MIX.G — панель SETTINGS (встроенный экран, не модалка).
   Вкладки: CFG | ROUTING | AUDIO | SCENE.
   Навигация по вкладкам — кнопки в subtop (строит index.html), здесь —
   содержимое активной вкладки.

     CFG     — кнопки +CHANNEL/+SUBGROUP/+FX/+AUX и вертикальные списки.
     ROUTING — патчинг In | Out (компактно, источники MASTER L/R + шины/AUX).
     AUDIO   — устройство/частота/блок + запуск/остановка.
     SCENE   — список сцен: сохранить, загрузить, переименовать, удалить.
   ========================================================================== */

const el = (tag, cls, html) => {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  if (html != null) e.innerHTML = html;
  return e;
};

import { renderRouting } from './routing-screen.js';

const fmtDate = s => {
  if (!s) return '';
  const d = new Date(s * 1000), p = n => String(n).padStart(2, '0');
  return `${p(d.getDate())}.${p(d.getMonth() + 1)} ${p(d.getHours())}:${p(d.getMinutes())}`;
};

/* ============================ CFG ============================ */
/* Подтверждение удаления (долгий тап по кнопке стрипа в CFG). */
function confirmDelete(kind, it, onRemove) {
  const label = { channels: 'канал', subgroup: 'сабгруппу', fx: 'FX', aux: 'AUX' }[kind] || 'стрип';
  const name = it.name || `${label} ${(it.id ?? 0) + 1}`;
  const back = el('div', 'askchan-back');
  const dlg = el('div', 'askchan');
  dlg.appendChild(el('div', 'askchan-title', `Удалить «${name}»?`));
  const row2 = el('div', 'askchan-row');
  const ok = el('button', 'askchan-b', 'Удалить');
  ok.style.borderColor = '#c94a4a'; ok.style.color = '#ff9a9a';
  const cancel = el('button', 'askchan-b askchan-cancel', 'Отмена');
  const close = () => back.remove();
  cancel.addEventListener('click', close);
  back.addEventListener('pointerdown', (e) => { if (e.target === back) close(); });
  ok.addEventListener('click', () => {
    close();
    // id передаём: канал удаляется КОНКРЕТНЫЙ (strip/remove ch=id);
    // шины/AUX/FX — только последние (их индексы связаны, движок проверит).
    onRemove?.(kind, it.id);
  });
  row2.append(ok, cancel);
  dlg.append(row2);
  back.append(dlg);
  document.body.append(back);
}

function renderCfg(ctx) {
  const root = el('div', 'set-cfg');
  const cols = [
    { kind: 'channels', label: 'CHANNEL', add: '+CHANNEL', items: ctx.session.strips, color: '--a1' },
    { kind: 'subgroup', label: 'SUBGROUP', add: '+SUBGROUP', items: ctx.session.buses, color: '--a2' },
    { kind: 'fx', label: 'FX', add: '+FX', items: ctx.session.fx, color: '--a3' },
    { kind: 'aux', label: 'AUX', add: '+AUX', items: ctx.session.auxes, color: '--a4' },
  ];
  for (const c of cols) {
    const col = el('div', 'set-cfg-col');
    col.dataset.kind = c.kind;
    col.appendChild(el('div', 'set-cfg-colh', c.label));
    // У каналов две кнопки: +MONO / +STEREO (стерео = два линкованных входа).
    const addRow = el('div', 'set-cfg-addrow');
    if (c.kind === 'channels') {
      const bm = el('button', 'subtop-add set-cfg-add', '+MONO');
      bm.addEventListener('click', () => ctx.onAdd(c.kind, false));
      const bs = el('button', 'subtop-add set-cfg-add', '+STEREO');
      bs.addEventListener('click', () => ctx.onAdd(c.kind, true));
      addRow.append(bm, bs);
    } else {
      const btn = el('button', 'subtop-add set-cfg-add', c.add);
      btn.addEventListener('click', () => ctx.onAdd(c.kind));
      addRow.append(btn);
    }
    const list = el('div', 'set-cfg-list');
    if (!c.items.length) list.appendChild(el('div', 'set-cfg-empty', 'пусто'));
    else for (const it of c.items) {
      // Кнопка-ячейка по размеру как в редакторах MUTEGROUP/VIEWGROUP.
      // Клик — ничего; двойной клик/тап — CFG стрипа; долгий тап/клик —
      // запрос на удаление с подтверждением.
      const row = el('button', 'set-cfg-item grp-cell', it.name || `${c.label} ${(it.id ?? 0) + 1}`);
      row.title = (it.name || '') + ' — двойной клик: CFG стрипа, долгий тап: удалить';
      row.style.setProperty('--fc', `var(${c.color})`);
      let holdTimer = 0, longFired = false, downId = -1, downX = 0, downY = 0;
      const cancelHold = () => { if (holdTimer) { clearTimeout(holdTimer); holdTimer = 0; } };
      const startHold = (id, x, y) => {
        cancelHold();
        downId = id; downX = x; downY = y; longFired = false;
        holdTimer = setTimeout(() => {
          holdTimer = 0;
          if (downId !== id) return;
          longFired = true;
          confirmDelete(c.kind, it, ctx.onRemove);
        }, 650);
      };
      const moveHold = (id, x, y) => {
        if (id !== downId) return;
        if (Math.hypot(x - downX, y - downY) > 12) { cancelHold(); downId = -1; }
      };
      const endHold = (id) => {
        if (id === downId) { cancelHold(); downId = -1; }
      };
      row.addEventListener('pointerdown', (e) => startHold(e.pointerId, e.clientX, e.clientY));
      row.addEventListener('pointermove', (e) => moveHold(e.pointerId, e.clientX, e.clientY));
      row.addEventListener('pointerup', (e) => endHold(e.pointerId));
      row.addEventListener('pointercancel', (e) => endHold(e.pointerId));
      row.addEventListener('pointerleave', (e) => moveHold(e.pointerId, -9999, -9999));
      // Клик — ничего не делает (и не даёт «клику» после долгого тапа).
      row.addEventListener('click', (e) => { e.preventDefault(); e.stopPropagation(); });
      row.addEventListener('dblclick', (e) => {
        e.preventDefault(); e.stopPropagation();
        if (longFired) return;
        ctx.onOpen(c.kind, it.id);
      });
      list.appendChild(row);
    }
    col.append(addRow, list);
    root.appendChild(col);
  }
  return root;
}

/* ============================ ROUTING ============================ */
// Запоминаем выбранную подвкладку IN/OUT между перерисовками (после патча
// экран перерисовывается — не сбрасываем на IN).
let routingSubTab = 'in';
function renderRoutingTab(ctx) {
  const root = el('div', 'set-routing');
  root.appendChild(renderRouting({
    data: ctx.routing || {},
    tab: routingSubTab,
    hideBuses: true,
    onTab: (k) => { routingSubTab = k; },
    handlers: {
      onPatchInput: ctx.onPatchInput,
      onPatchInputR: ctx.onPatchInputR,
      onOutputSet: ctx.onOutputSet,
      onAddOutput: ctx.onAddOutput,
      onRemoveChannel: () => {},
      onRefresh: ctx.reload,
    },
  }));
  // --- Мастер → матрица (режим post-master у AUX) ---
  // Аналог «послать мастер в матрицу»: AUX питается сигналом мастера
  // (после его фейдера) и обрабатывается после него. В мастер не возвращается.
  const auxes = (ctx.routing && ctx.routing.auxes) || [];
  const sec = el('div', 'patch-sends rt-matrix');
  sec.appendChild(el('h4', 'patch-h', 'Мастер → матрица (AUX post-master)'));
  if (!auxes.length) {
    sec.appendChild(el('div', 'patch-empty', 'AUX-шин нет — создайте в SETTINGS → CFG.'));
  } else {
    const row = el('div', 'rt-matrix-row');
    auxes.forEach(a => {
      const on = !!a.post_master;
      const b = el('button', 'rt-matrix-btn' + (on ? ' on' : ''), (a.name || ('AUX ' + (a.id + 1))) + (on ? '  ● пост-мастер' : ''));
      b.title = (a.name || ('AUX ' + (a.id + 1))) + ' — режим матрицы (post-master): ' + (on ? 'вкл' : 'выкл');
      b.addEventListener('click', () => ctx.onMasterToAux && ctx.onMasterToAux(a.id, !on));
      row.appendChild(b);
    });
    sec.appendChild(row);
  }
  root.appendChild(sec);
  return root;
}

/* ============================ AUDIO ============================ */
function renderAudio(ctx) {
  const root = el('div', 'set-audio');
  const a = ctx.audio || {};
  const cur = a.current || {};
  const devs = Array.isArray(a.devices) ? a.devices : [];

  const field = (label, node) => { const w = el('label', 'st-field'); w.append(el('span', 'cfg-label', label), node); return w; };
  const sel = (list, value, allowEmpty) => {
    const s = el('select', 'cfg-select sd-select');
    if (allowEmpty) { const o = el('option', null, '— нет —'); o.value = ''; if (!value) o.selected = true; s.append(o); }
    for (const d of list) { const o = el('option', null, d); o.value = d; if (d === value) o.selected = true; s.append(o); }
    return s;
  };
  const inSel = sel(devs, cur.in ?? '', true);
  const outSel = sel(devs, cur.out ?? 'default', false);
  const rate = el('input', 'cfg-input'); rate.type = 'number'; rate.value = String(cur.rate ?? 48000);
  const period = el('select', 'cfg-select sd-select');
  [32, 48, 64, 96, 128, 256, 512, 1024].forEach(v => { const o = el('option', null, String(v)); o.value = String(v); if (v === (cur.period ?? 64)) o.selected = true; period.append(o); });
  const inCh = el('select', 'cfg-select sd-select'), outCh = el('select', 'cfg-select sd-select');
  [2, 4, 6, 8, 12, 16, 18, 24, 32].forEach(v => { const oi = el('option', null, String(v)); oi.value = String(v); if (v === (cur.inCh ?? 18)) oi.selected = true; inCh.append(oi); const oo = el('option', null, String(v)); oo.value = String(v); if (v === (cur.outCh ?? 18)) oo.selected = true; outCh.append(oo); });

  const grid = el('div', 'st-grid');
  grid.append(field('Вход', inSel), field('Выход', outSel),
              field('Частота, Гц', rate), field('Блок, сэмплов', period),
              field('Входов', inCh), field('Выходов', outCh));

  const status = el('div', 'st-status');
  const s0 = a.status;
  status.textContent = a.running && s0
    ? `Работает · ${s0.rate} Гц · блок ${s0.period} · ${s0.dsp_load_pct?.toFixed(1) ?? '?'}% · xrun ${s0.xruns ?? 0}`
    : 'Движок остановлен';
  status.classList.toggle('on', !!a.running);

  const err = el('div', 'pk-error');
  const stBtn = el('button', 'btn-start', 'Запустить');
  const spBtn = el('button', 'btn-editor', 'Остановить');
  const row = el('div', 'st-actions'); row.append(spBtn, stBtn);

  stBtn.addEventListener('click', async () => {
    stBtn.disabled = true; err.textContent = '';
    try {
      await a.onStart?.({ transport: 'alsa', in_device: inSel.value, out_device: outSel.value,
        rate: Number(rate.value) || 48000, period: Number(period.value) || 64,
        in_ch: Number(inCh.value) || 2, out_ch: Number(outCh.value) || 2 });
      ctx.reload();
    } catch (e) { err.textContent = e?.message || String(e); stBtn.disabled = false; }
  });
  spBtn.addEventListener('click', async () => {
    try { await a.onStop?.(); ctx.reload(); } catch (e) { err.textContent = e?.message || String(e); }
  });

  root.append(el('div', 'st-section', 'Аудиоустройство'), grid,
    el('div', 'sd-hint', 'Только hardware. Частота должна совпадать с аппаратной.'), status, row, err);
  return root;
}

/* ============================ SCENE ============================ */
// Шоу = проект (набор сцен), сцена = снимок микса (звук + раскладка UI).
// ctx.scenes: { currentShow, scenes:[{name,modified}], activeScene, list() показываем сцены.
function renderScene(ctx) {
  const root = el('div', 'set-scene');
  const s = ctx.scenes || {};
  const err = el('div', 'pk-error');
  const sceneName = el('div', 'st-scene-cur', 'Текущая сцена: <b>' + (s.activeScene || '—') + '</b>');

  /* --- Выбор шоу --- */
  const showSel = el('select', 'cfg-select sd-select st-show-sel');
  const shows = s.shows || [];
  for (const sh of shows) {
    const o = el('option', null, sh.name); o.value = sh.name;
    if (sh.name === s.currentShow) o.selected = true;
    showSel.append(o);
  }
  if (!shows.length) { const o = el('option', null, s.currentShow || 'default'); o.value = s.currentShow || 'default'; showSel.append(o); }
  showSel.addEventListener('change', async () => {
    err.textContent = '';
    try { await s.onSelectShow?.(showSel.value); ctx.reload(); } catch (e) { err.textContent = e?.message || String(e); }
  });
  const newShowIn = el('input', 'cfg-input'); newShowIn.placeholder = 'Новое шоу…'; newShowIn.spellcheck = false;
  const newShowBtn = el('button', 'btn-editor', '+ Создать шоу');
  newShowBtn.addEventListener('click', async () => {
    const nm = newShowIn.value.trim(); if (!nm) { newShowIn.focus(); return; }
    err.textContent = '';
    try { await s.onCreateShow?.(nm); newShowIn.value = ''; ctx.reload(); } catch (e) { err.textContent = e?.message || String(e); }
  });
  const delShowBtn = el('button', 'btn-editor st-show-del', 'Удалить шоу');
  let delArmed = false;
  delShowBtn.addEventListener('click', async () => {
    if (!delArmed) { delArmed = true; delShowBtn.textContent = 'Точно удалить?'; setTimeout(() => { if (delShowBtn.isConnected) { delArmed = false; delShowBtn.textContent = 'Удалить шоу'; } }, 3000); return; }
    err.textContent = '';
    try { await s.onRemoveShow?.(showSel.value); delArmed = false; delShowBtn.textContent = 'Удалить шоу'; ctx.reload(); } catch (e) { delArmed = false; delShowBtn.textContent = 'Удалить шоу'; err.textContent = e?.message || String(e); }
  });
  const showRow = el('div', 'st-show-row'); showRow.append(showSel, newShowIn, newShowBtn, delShowBtn);

  /* --- Сохранение сцены --- */
  const nameIn = el('input', 'cfg-input');
  nameIn.value = s.activeScene || ''; nameIn.placeholder = 'Название сцены…'; nameIn.spellcheck = false;
  const saveBtn = el('button', 'btn-start', 'Сохранить сцену');
  const saveAsBtn = el('button', 'btn-editor', 'Сохранить как…');
  const row = el('div', 'st-actions'); row.append(saveAsBtn, saveBtn);
  const doSave = async (name) => {
    err.textContent = '';
    try { await s.onSave?.(name); ctx.reload(); } catch (e) { err.textContent = e?.message || String(e); }
  };
  saveBtn.addEventListener('click', () => doSave(nameIn.value.trim() || 'Scene 1'));
  saveAsBtn.addEventListener('click', () => { nameIn.value = ''; nameIn.placeholder = 'Название новой сцены…'; nameIn.focus(); });

  /* --- Список сцен текущего шоу --- */
  const list = el('div', 'st-list');
  const items = s.scenes || [];
  if (!items.length) list.appendChild(el('div', 'clap-loading', 'Сцен нет — сохраните текущий микс как сцену'));
  for (const it of items) {
    const rowEl = el('div', 'st-item' + (it.name === s.activeScene ? ' cur' : ''));
    const main = el('div', 'st-item-main');
    main.append(el('span', 'st-item-name', it.name), el('span', 'st-item-meta', fmtDate(it.modified)));
    const acts = el('div', 'st-item-acts');
    const open = el('button', 'st-act', 'Восстановить');
    const ren  = el('button', 'st-act', 'Имя');
    const del  = el('button', 'st-act danger', 'Удалить');
    open.addEventListener('click', async () => {
      err.textContent = '';
      try { await s.onLoad?.(it.name); ctx.reload(); } catch (e) { err.textContent = e?.message || String(e); }
    });
    ren.addEventListener('click', async () => {
      const nn = prompt('Новое имя сцены:', it.name);
      if (!nn || nn.trim() === it.name) return;
      err.textContent = '';
      try { await s.onRename?.(it.name, nn.trim()); ctx.reload(); } catch (e) { err.textContent = e?.message || String(e); }
    });
    let armed = false;
    del.addEventListener('click', async () => {
      if (!armed) { armed = true; del.textContent = 'Точно?'; setTimeout(() => { if (del.isConnected) { armed = false; del.textContent = 'Удалить'; } }, 3000); return; }
      err.textContent = '';
      try { await s.onRemove?.(it.name); ctx.reload(); } catch (e) { err.textContent = e?.message || String(e); }
    });
    acts.append(open, ren, del);
    rowEl.append(main, acts);
    list.appendChild(rowEl);
  }

  const f = (label, node) => { const w = el('label', 'st-field'); w.append(el('span', 'cfg-label', label), node); return w; };
  root.append(el('div', 'st-section', 'Шоу'), showRow, sceneName,
              el('div', 'st-section', 'Сцена'), f('Название', nameIn), row,
              el('div', 'st-section', 'Сцены шоу'), list, err);
  return root;
}

/* ============================ THEME ============================ */
function renderTheme(ctx) {
  const root = el('div', 'set-theme');
  const t = (ctx && ctx.theme) || {};
  const themes = t.list || [];
  const cur = t.current || 'ref';
  const grid = el('div', 'set-theme-grid');
  for (const th of themes) {
    const card = el('button', 'set-theme-card' + (th.id === cur ? ' on' : ''));
    card.style.setProperty('--sw-bg', th.preview?.bg || '#14161a');
    card.style.setProperty('--sw-a', th.preview?.accent || '#4fc3f7');
    card.innerHTML = '<span class="set-theme-swatch"></span>' +
      '<span class="set-theme-name">' + th.name + '</span>' +
      '<span class="set-theme-desc">' + (th.desc || '') + '</span>';
    card.addEventListener('click', () => { t.onSet && t.onSet(th.id); });
    grid.appendChild(card);
  }
  root.append(el('div', 'st-section', 'Тема оформления'), grid);

  // Профиль касания (крупные зоны для пальца): Auto / On / Off.
  const touchMode = (ctx && ctx.theme && ctx.theme.touch) || 'auto';
  const touchSec = el('div', 'st-section', 'Профиль касания (планшет)');
  const touchRow = el('div', 'set-touch-row');
  const opts = [['auto', 'Авто'], ['on', 'Вкл'], ['off', 'Выкл']];
  for (const [id, lbl] of opts) {
    const b = el('button', 'set-touch-btn' + (id === touchMode ? ' on' : ''), lbl);
    b.addEventListener('click', () => {
      if (ctx && ctx.theme && ctx.theme.onTouch) ctx.theme.onTouch(id);
    });
    touchRow.appendChild(b);
  }
  const hint = el('div', 'set-touch-hint',
    touchMode === 'auto' ? 'Авто: крупные зоны, если сенсор или узкий экран'
    : touchMode === 'on' ? 'Вкл: крупные зоны касания всегда'
    : 'Выкл: плотный вид (мышь)');
  touchSec.append(touchRow, hint);
  root.append(touchSec);

  return root;
}

/**
 * @param {'cfg'|'routing'|'audio'|'scene'|'theme'} tab
 * @param {object} ctx  { session, routing, audio, scenes, onAdd, onOpen, onRemove,
 *                        onPatchInput, onOutputSet, reload }
 */
export function renderSettingsTab(tab, ctx) {
  const root = el('div', 'settings-screen');
  let body;
  if (tab === 'cfg') body = renderCfg(ctx);
  else if (tab === 'routing') body = renderRoutingTab(ctx);
  else if (tab === 'audio') body = renderAudio(ctx);
  else if (tab === 'theme') body = renderTheme(ctx);
  else body = renderScene(ctx);
  root.appendChild(body);
  return root;
}
