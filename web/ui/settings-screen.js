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
  const label = { channels: 'channel', subgroup: 'subgroup', fx: 'FX', aux: 'AUX' }[kind] || 'strip';
  const name = it.name || `${label} ${(it.id ?? 0) + 1}`;
  const back = el('div', 'askchan-back');
  const dlg = el('div', 'askchan');
  dlg.appendChild(el('div', 'askchan-title', `Delete «${name}»?`));
  const row2 = el('div', 'askchan-row');
  const ok = el('button', 'askchan-b', 'Delete');
  ok.style.borderColor = '#c94a4a'; ok.style.color = '#ff9a9a';
  const cancel = el('button', 'askchan-b askchan-cancel', 'Cancel');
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
    if (!c.items.length) list.appendChild(el('div', 'set-cfg-empty', 'empty'));
    else for (const it of c.items) {
      // Кнопка-ячейка по размеру как в редакторах MUTEGROUP/VIEWGROUP.
      // Клик — ничего; двойной клик/тап — CFG стрипа; долгий тап/клик —
      // запрос на удаление с подтверждением.
      const row = el('button', 'set-cfg-item grp-cell', it.name || `${c.label} ${(it.id ?? 0) + 1}`);
      row.title = (it.name || '') + ' — double-click: strip CFG, long-press: delete';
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
  sec.appendChild(el('h4', 'patch-h', 'Master → matrix (AUX post-master)'));
  if (!auxes.length) {
    sec.appendChild(el('div', 'patch-empty', 'No AUX buses — create one in SETTINGS → CFG.'));
  } else {
    const row = el('div', 'rt-matrix-row');
    auxes.forEach(a => {
      const on = !!a.post_master;
      const b = el('button', 'rt-matrix-btn' + (on ? ' on' : ''), (a.name || ('AUX ' + (a.id + 1))) + (on ? '  ● post-master' : ''));
      b.title = (a.name || ('AUX ' + (a.id + 1))) + ' — matrix mode (post-master): ' + (on ? 'on' : 'off');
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
    if (allowEmpty) { const o = el('option', null, '— none —'); o.value = ''; if (!value) o.selected = true; s.append(o); }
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
  grid.append(field('Input', inSel), field('Output', outSel),
              field('Rate, Hz', rate), field('Buffer, samples', period),
              field('Inputs', inCh), field('Outputs', outCh));

  const status = el('div', 'st-status');
  const s0 = a.status;
  status.textContent = a.running && s0
    ? `Running · ${s0.rate} Hz · buffer ${s0.period} · ${s0.dsp_load_pct?.toFixed(1) ?? '?'}% · xrun ${s0.xruns ?? 0}`
    : 'Engine stopped';
  status.classList.toggle('on', !!a.running);

  const err = el('div', 'pk-error');
  const stBtn = el('button', 'btn-start', 'Start');
  const spBtn = el('button', 'btn-editor', 'Stop');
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

  root.append(el('div', 'st-section', 'Audio device'), grid,
    el('div', 'sd-hint', 'Hardware only. Rate must match the hardware rate.'), status, row, err);
  return root;
}

/* ============================ SCENE ============================ */
// Сцена = снимок микса (звук + раскладка + источники записи). Сцены лежат
// в папках (папка = раньше «шоу»; на диске ~/.config/mixg/shows/<папка>/).
// Слева — папки (скроллируемый список), справа — сцены выбранной папки.
// Кнопки: SAVE (сохранить текущий микс как сцену в папку), RENAME, DELETE.
// ctx.scenes: { currentFolder, activeScene, folders:[{name,scenes}],
//               scenes:[{name,modified}], onSelectFolder, onSave, onLoad,
//               onRename, onRemove, onCreateFolder, onRenameFolder, onRemoveFolder }
function renderScene(ctx) {
  const root = el('div', 'set-scene');
  const s = ctx.scenes || {};
  const err = el('div', 'pk-error');
  const folders = s.folders || [];
  const curFolder = s.currentFolder || 'default';
  const curScenes = s.scenes || [];
  const sceneName = el('div', 'st-scene-cur',
    'Current scene: <b>' + (s.activeScene || '—') + '</b>' +
    ' · Folder: <b>' + curFolder + '</b>');

  const fail = (e) => { err.textContent = e?.message || String(e); };
  const run = async (fn) => { err.textContent = ''; try { await fn(); ctx.reload(); } catch (e) { fail(e); } };

  // --- папки: скроллируемый список ---
  const folderList = el('div', 'sc-list');
  for (const f of folders) {
    const it = el('div', 'sc-item' + (f.name === curFolder ? ' on' : ''));
    it.append(el('span', 'sc-item-name', f.name),
              el('span', 'sc-item-meta', String((f.scenes || []).length)));
    it.addEventListener('click', () => run(() => s.onSelectFolder?.(f.name)));
    folderList.appendChild(it);
  }
  if (!folders.length) folderList.appendChild(el('div', 'clap-loading', 'No folders'));

  const newFolderIn = el('input', 'cfg-input'); newFolderIn.placeholder = 'New folder…'; newFolderIn.spellcheck = false;
  const addFolderBtn = el('button', 'st-act', '+ FOLDER');
  addFolderBtn.addEventListener('click', () => {
    const nm = newFolderIn.value.trim(); if (!nm) { newFolderIn.focus(); return; }
    run(async () => { await s.onCreateFolder?.(nm); newFolderIn.value = ''; });
  });
  const folderDelBtn = el('button', 'st-act danger', 'DELETE');
  armConfirm(folderDelBtn, 'DELETE', () => run(() => s.onRemoveFolder?.(curFolder)));
  const folderRenameBtn = el('button', 'st-act', 'RENAME');
  folderRenameBtn.addEventListener('click', () => {
    const nn = prompt('New folder name:', curFolder);
    if (!nn || nn.trim() === curFolder) return;
    run(() => s.onRenameFolder?.(curFolder, nn.trim()));
  });
  const folderCtrl = el('div', 'sc-ctrl'); folderCtrl.append(addFolderBtn, folderRenameBtn, folderDelBtn);
  folderCtrl.append(newFolderIn);

  // --- сцены выбранной папки: скроллируемый список ---
  // Клик — ТОЛЬКО выбор (подсветка), НЕ загрузка: загрузка сцены
  // затирает текущие настройки микса → только по отдельной кнопке
  // LOAD с подтверждением (armConfirm).
  let selectedScene = s.activeScene && curScenes.some(x => x.name === s.activeScene)
    ? s.activeScene : null;
  const sceneList = el('div', 'sc-list');
  const rowsOf = [];
  const renderRows = () => {
    for (const r of rowsOf) r.classList.toggle('on', r.dataset.scene === selectedScene);
  };
  for (const it of curScenes) {
    const row = el('div', 'sc-item' + (it.name === selectedScene ? ' on' : ''));
    row.dataset.scene = it.name;
    row.append(el('span', 'sc-item-name', it.name), el('span', 'sc-item-meta', fmtDate(it.modified)));
    row.addEventListener('click', () => { selectedScene = it.name; renderRows(); });
    rowsOf.push(row);
    sceneList.appendChild(row);
  }
  if (!curScenes.length) sceneList.appendChild(el('div', 'clap-loading', 'No scenes — save the current mix'));

  // --- действия со сценами: сохранить (имя = текущая сцена или ввод) ---
  const nameIn = el('input', 'cfg-input');
  nameIn.value = s.activeScene || ''; nameIn.placeholder = 'Scene name…'; nameIn.spellcheck = false;
  const saveBtn = el('button', 'st-act', 'SAVE');
  saveBtn.addEventListener('click', () => run(() => {
    const nm = nameIn.value.trim();
    if (!nm) { nameIn.focus(); return; }
    return s.onSave?.(nm);
  }));
  const sceneRenameBtn = el('button', 'st-act', 'RENAME');
  sceneRenameBtn.addEventListener('click', () => {
    const sel = (curScenes.find(x => x.name === s.activeScene) || curScenes[0]);
    if (!sel) return;
    const nn = prompt('New scene name:', sel.name);
    if (!nn || nn.trim() === sel.name) return;
    run(() => s.onRename?.(sel.name, nn.trim()));
  });
  const sceneDelBtn = el('button', 'st-act danger', 'DELETE');
  armConfirm(sceneDelBtn, 'DELETE', () => {
    const sel = (curScenes.find(x => x.name === s.activeScene) || curScenes[0]);
    if (!sel) return; run(() => s.onRemove?.(sel.name));
  });
  const sceneCtrl = el('div', 'sc-ctrl');
  // LOAD — отдельная кнопка: загрузить ВЫБРАННУЮ сцену (вторым кликом —
  // подтверждение; настройки текущего микса будут заменены).
  const loadBtn = el('button', 'st-act primary', 'LOAD');
  loadBtn.title = 'Load the selected scene (replaces current mix) — click twice to confirm';
  armConfirm(loadBtn, 'LOAD', () => {
    if (!selectedScene) { err.textContent = 'Select a scene first'; return; }
    run(() => s.onLoad?.(selectedScene));
  });
  sceneCtrl.append(loadBtn, saveBtn, sceneRenameBtn, sceneDelBtn, nameIn);

  const cols = el('div', 'sc-cols');
  const left = el('div', 'sc-col'); left.append(el('div', 'st-section', 'FOLDERS'), folderList, folderCtrl);
  const right = el('div', 'sc-col'); right.append(el('div', 'st-section', 'SCENES · ' + curFolder), sceneList, sceneCtrl);
  cols.append(left, right);
  root.append(sceneName, cols, err);
  return root;
}

// Кнопка с подтверждением (второй клик в течение 3 с — действие).
function armConfirm(btn, label, onConfirm) {
  let armed = false;
  btn.addEventListener('click', () => {
    if (!armed) {
      armed = true; btn.textContent = 'REALLY?';
      setTimeout(() => { if (btn.isConnected) { armed = false; btn.textContent = label; } }, 3000);
      return;
    }
    armed = false; btn.textContent = label; onConfirm();
  });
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
  root.append(el('div', 'st-section', 'Theme'), grid);

  // Профиль касания (крупные зоны для пальца): Auto / On / Off.
  const touchMode = (ctx && ctx.theme && ctx.theme.touch) || 'auto';
  const touchSec = el('div', 'st-section', 'Touch profile (tablet)');
  const touchRow = el('div', 'set-touch-row');
  const opts = [['auto', 'Auto'], ['on', 'On'], ['off', 'Off']];
  for (const [id, lbl] of opts) {
    const b = el('button', 'set-touch-btn' + (id === touchMode ? ' on' : ''), lbl);
    b.addEventListener('click', () => {
      if (ctx && ctx.theme && ctx.theme.onTouch) ctx.theme.onTouch(id);
    });
    touchRow.appendChild(b);
  }
  const hint = el('div', 'set-touch-hint',
    touchMode === 'auto' ? 'Auto: large targets on touch or narrow screens'
    : touchMode === 'on' ? 'On: large touch targets always'
    : 'Off: compact view (mouse)');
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
