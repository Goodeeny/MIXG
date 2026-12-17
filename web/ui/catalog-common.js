/* Общие помощники для страниц-каталогов UI (ui-strips / ui-controls / ui-windows).
   Гарантируют ОДИНАКОВЫЕ пропорции, что и в приложении: всё в u-единицах,
   стрипы — из реальных шаблонов layout-model, блоки — через renderBlock. */
import * as M from './layout-model.js';
import { renderBlock, renderStrip } from './renderer.js';
import { makeKnob, KNOB_SIZE } from './native-controls.js';
import { applyTheme } from './theme.js';

// Фиксируем u как в приложении (min(W/72,H/36)); применяется при загрузке.
export function initUnits() { M.applyU(); }

export const el = (tag, cls, html) => {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  if (html != null) e.innerHTML = html;
  return e;
};

// Фейковый контекст (значения превью).
let ledClip = 1;
export const fakeCtx = () => ({
  scope: 'template', zone: 'channels', color: '--a1',
  value: (p) => p === 'pan' ? 0.15 : p === 'trimDb' ? 3 : 0,
  set: () => {}, state: (p) => p === 'solo' || p === 'mute', toggle: () => {},
  level: () => 0.62, levelL: () => 0.55, levelR: () => 0.70,
  title: () => 'CH 1', titleColor: () => 'var(--a1)',
});

const screen = {};

// Один блок вида kind в коробке ровно его размера (в u), как в приложении.
export function blockCell(kind, { w = 6, h = 3, props = {}, bind = null, label } = {}) {
  const u = M.getU ? M.getU() : 14;
  const ctx = fakeCtx();
  const b = { id: kind + Math.random(), kind, x: 0, y: 0, w, h, color: '--a1',
              props, bind: bind ? { param: bind } : {} };
  const box = el('div', 'blockbox');
  box.style.width = (w * u) + 'px';
  box.style.height = (h * u) + 'px';
  box.style.setProperty('--fc', 'var(--a1)');  // цвет полосы для превью
  const node = renderBlock(screen, b, ctx);
  node.style.left = '0'; node.style.top = '0';
  box.append(node);
  const cell = el('div', 'cell');
  cell.append(box, el('div', 'cap', label || kind));
  return cell;
}

// Целый стрип из шаблона (channel/subgroup/aux/fx/master) — точные пропорции.
export function stripCell(template, label, color = 'var(--a1)', maxRows = 40) {
  const u = M.getU ? M.getU() : 14;
  const tpl = template();
  const rows = Math.min(tpl.h || 40, maxRows);
  const box = el('div', 'stripbox');
  box.style.width = (tpl.w * u) + 'px';
  box.style.height = (rows * u) + 'px';
  const strip = renderStrip(screen, tpl, fakeCtx());
  strip.style.setProperty('--fc', color);
  box.append(strip);
  const cell = el('div', 'cell');
  cell.append(box, el('div', 'cap', label));
  return cell;
}

/* Полный каталог всех элементов в текущей теме. Вызывается из каждого
   файла темы (ui-theme-live/lmx/default.html). themeId — id темы для
   applyTheme (canvas-кнобы/паннеры/метры берут её токены). */
export function buildCatalog(themeLabel, themeId) {
  if (themeId) applyTheme(themeId);
  const page = catalogPage('Все элементы — тема ' + themeLabel);
  const tag = el('div', 'cat-theme-tag', themeLabel);
  document.body.append(tag);
  const nav = el('div', 'cat-nav');
  nav.innerHTML = '<a href="ui-theme-live.html">Live (плоская)</a>' +
                  '<a href="ui-theme-lmx.html">LMX (простая)</a>' +
                  '<a href="ui-theme-default.html">Стандарт</a>' +
                  '<a href="ui-theme-ref.html">Референс</a>' +
                  '<a href="ui-theme-aurora.html">Aurora</a>' +
                  '<a href="ui-theme-zed.html">Zed</a>';
  page.root.append(nav);

  buildTop(page);
  buildStripBlocks(page);
  buildStrips(page);
  buildKnobs(page);
  buildButtons(page);
  buildMeters(page);
  buildDialogs(page);
  buildMisc(page);
  buildSettings(page);
}

function buildTop(page) {
  const s = page.section('Верхнее меню (.top / .subtop)',
    'Навигация-виды (.mode), кнопки создания (.subtop-add), вкладки (.subtop-tab).');
  const row = el('div', 'row');
  const brand = el('span', 'brand');
  brand.innerHTML = '<span>MIX</span><span class="brand-dot">.</span><span class="brand-g">G</span>';
  const bc = el('div', 'cell'); bc.append(brand, el('div', 'cap', 'логотип .brand')); row.append(bc);
  [['MIX', true], ['CHANNELS', false], ['SUBGROUP', false], ['FX', false], ['AUX', false], ['SETTINGS', false]].forEach(([t, act]) => {
    const b = el('button', 'mode' + (act ? ' active' : ''), t);
    const c = el('div', 'cell'); c.append(b, el('div', 'cap', act ? 'активная' : 'обычная')); row.append(c);
  });
  ['+CHANNEL', '+SUBGROUP', '+FX', '+AUX'].forEach(t => {
    const b = el('button', 'subtop-add', t); const c = el('div', 'cell'); c.append(b, el('div', 'cap', '.subtop-add')); row.append(c);
  });
  s.append(row);
  const row2 = el('div', 'row'); row2.style.marginTop = '16px';
  [['CFG', true], ['ROUTING', false], ['AUDIO', false], ['SCENE', false], ['× Закрыть', false]].forEach(([t, act]) => {
    const cls = t.startsWith('×') ? 'st-tab subtop-tab subtop-back' : 'st-tab subtop-tab';
    const b = el('button', cls + (act ? ' active' : ''), t);
    const c = el('div', 'cell'); c.append(b, el('div', 'cap', '.subtop-tab')); row2.append(c);
  });
  s.append(row2);
}

function buildStripBlocks(page) {
  const s = page.section('Блоки полосы (компоненты шаблона)',
    'Из них состоит полоса. panner · meter · scale · fader · led · button · toggle · name · knob · slider.');
  const row = el('div', 'row');
  row.append(
    blockCell('panner', { w: 6, h: 4.8, bind: 'pan', label: 'PAN' }),
    blockCell('meter', { w: 1, h: 12, props: { fill: true, body: true }, bind: 'meter', label: 'METR' }),
    blockCell('scale', { w: 1.4, h: 12, props: { body: true }, label: 'SCALE' }),
    blockCell('fader', { w: 2.6, h: 12, props: { body: true }, bind: 'faderDb', label: 'FADER' }),
    blockCell('led', { w: 2.6, h: 0.9, bind: 'clip', label: 'CLIP' }),
    blockCell('button', { w: 3.6, h: 1.5, props: { text: 'SOLO', style: 'solo' }, bind: 'solo', label: 'SOLO' }),
    blockCell('button', { w: 3.6, h: 1.6, props: { text: 'MUTE', style: 'mute' }, bind: 'mute', label: 'MUTE' }),
    blockCell('toggle', { w: 3.6, h: 1.5, props: { text: 'PHASE' }, bind: 'phase', label: 'TOGGLE' }),
    blockCell('name', { w: 6, h: 2.8, label: 'NAME' }),
    blockCell('knob', { w: 3, h: 3, bind: 'pan', label: 'KNOB' }),
    blockCell('slider', { w: 4, h: 2, bind: 'faderDb', label: 'SLIDER' }),
    blockCell('select', { w: 5, h: 2, label: 'SELECT' }),
  );
  s.append(row);
}

function buildStrips(page) {
  const s = page.section('Целые стрипы (готовые полосы)',
    'Канал · Сабгруппа · AUX · FX · Мастер. Пропорции — из шаблонов (6u × 40u).');
  const row = el('div', 'row');
  row.append(
    stripCell(M.channelTemplate,  'CHANNEL',  'var(--a1)'),
    stripCell(M.subgroupTemplate, 'SUBGROUP', 'var(--a2)'),
    stripCell(M.auxTemplate,      'AUX',      'var(--a4)'),
    stripCell(M.fxTemplate,       'FX',       'var(--a3)'),
    stripCell(M.masterTemplate,   'MASTER',   'var(--info)'),
  );
  s.append(row);
}

function buildKnobs(page) {
  const s = page.section('Кнобы и контролы плагинов',
    'Единый KNOB_SIZE. Селекты/чекбоксы — .native-select / .native-chk / .eq-chk.');
  const row = el('div', 'row');
  const kn1 = makeKnob({ min: 0, max: 100, value: 42, label: 'GAIN', unit: 'dB', size: KNOB_SIZE, onChange: () => {} });
  const kn2 = makeKnob({ min: 20, max: 20000, value: 1000, label: 'FREQ', unit: 'Hz', log: true, size: KNOB_SIZE, onChange: () => {} });
  const kn3 = makeKnob({ min: 0.1, max: 20, value: 2.5, label: 'Q', unit: '', log: true, size: KNOB_SIZE, onChange: () => {} });
  [kn1, kn2, kn3].forEach(k => { const c = el('div', 'cell'); c.append(k, el('div', 'cap', 'knob')); row.append(c); });
  const sel = el('select', 'native-select'); ['Peak', 'Low Shelf', 'High Shelf', 'Hi-Pass', 'Lo-Pass', 'Notch', 'Band-Pass'].forEach(t => sel.append(el('option', null, t)));
  const c1 = el('div', 'cell'); c1.append(sel, el('div', 'cap', '.native-select')); row.append(c1);
  const chk = el('label', 'native-chk'); chk.append(el('input')); chk.append(document.createTextNode('Checkbox'));
  const c2 = el('div', 'cell'); c2.append(chk, el('div', 'cap', '.native-chk')); row.append(c2);
  const chk2 = el('label', 'eq-chk'); const ci = el('input'); ci.type = 'checkbox'; ci.checked = true; chk2.append(ci, document.createTextNode('EQ checkbox'));
  const c3 = el('div', 'cell'); c3.append(chk2, el('div', 'cap', '.eq-chk')); row.append(c3);
  s.append(row);
}

function buildButtons(page) {
  const s = page.section('Кнопки действий', 'Основные классы кнопок.');
  const row = el('div', 'row');
  const mk = (cls, label) => { const b = el('button', cls, label); const c = el('div', 'cell'); c.append(b, el('div', 'cap', '.' + cls)); row.append(c); };
  mk('btn-start', 'СТАРТ'); mk('btn-editor', 'Редактор'); mk('btn-editor on', 'ON');
  mk('sg-btn', 'sg-btn'); mk('sg-btn primary', 'primary'); mk('sg-btn danger', 'danger');
  mk('sg-chip', 'chip'); mk('sg-chip sel', 'chip sel'); mk('patch-add', '+ Создать');
  s.append(row);
}

function buildMeters(page) {
  const s = page.section('Метры и индикаторы', '.ch-meter L/R, клип-LED, .top-meters, .led.');
  const row = el('div', 'row');
  const mwrap = el('div', 'cell'); const mbox = el('div'); mbox.style.cssText = 'display:flex;gap:4px;height:160px';
  ['L', 'R'].forEach(ch => { const m = el('div', 'ch-meter'); m.dataset.chan = ch; m.style.cssText = 'width:10px;height:100%;position:relative'; const fill = el('div', 'ch-meter-fill'); fill.style.cssText = 'position:absolute;left:0;right:0;bottom:0;height:65%;background:linear-gradient(0deg,#3ddc84,#ffd23f 70%,#ff6b6b)'; m.append(fill); mbox.append(m); });
  mwrap.append(mbox, el('div', 'cap', '.ch-meter L/R')); row.append(mwrap);
  const lc = el('div', 'cell'); lc.append(el('div', 'led'), el('div', 'cap', '.led (clip)')); row.append(lc);
  const tm = el('div', 'cell'); const tmBox = el('div', 'top-meters'); tmBox.style.cssText = 'display:flex;align-items:flex-end;gap:2px;height:120px;background:#0f1216;padding:6px;border-radius:6px';
  [0.8, 0.55, 0.3, 0.9, 0.15, 0.7].forEach(v => { const col = el('div', 'tmv'); col.style.cssText = 'width:6px;height:100%;background:#0f1216;border-radius:2px;display:flex;align-items:flex-end'; const f = el('div', 'tmv-fill'); f.style.cssText = 'width:100%;height:' + (v * 100) + '%;background:linear-gradient(0deg,#3ddc84,#ffd23f 70%,#ff6b6b)'; col.append(f); tmBox.append(col); });
  tm.append(tmBox, el('div', 'cap', '.top-meters')); row.append(tm);
  s.append(row);
}

function buildDialogs(page) {
  const s = page.section('Окна и диалоги', 'Каркас .pk-dialog с полем и кнопками.');
  const row = el('div', 'row');
  const d = el('div', 'pk-dialog'); d.style.cssText = 'position:relative;width:420px;max-height:none';
  d.append(el('div', 'pk-head', '<div class="pk-title">Заголовок окна</div><button class="pk-close">×</button>'));
  const body = el('div'); body.style.padding = '14px 16px';
  const f = el('label', 'st-field'); const sl = el('select', 'cfg-select sd-select'); ['hw:0,0', 'hw:1,3'].forEach(x => sl.append(el('option', null, x))); f.append(el('span', 'cfg-label', 'Поле выбора'), sl); body.append(f);
  const acts = el('div', 'st-actions'); acts.style.cssText = 'padding:0 16px 14px'; acts.append(el('button', 'btn-editor', 'Отмена'), el('button', 'btn-start', 'ОК'));
  d.append(body, el('div', 'pk-error', ''), acts);
  const dc = el('div', 'cell'); dc.append(d, el('div', 'cap', '.pk-dialog')); row.append(dc);
  s.append(row);
}

function buildMisc(page) {
  const s = page.section('Статус, сводка, прочее', '.stat, .top-meter, .cfg-input, .hint, .toast.');
  const row = el('div', 'row');
  const st = el('div', 'cell'); const stat = el('span', 'stat live'); stat.append(el('i', 'stat-dot'), el('span', null, '48000 Гц · блок 64 · 0 xrun')); st.append(stat, el('div', 'cap', '.stat.live')); row.append(st);
  const tm2 = el('div', 'cell'); const tmm = el('div', 'top-meter'); ['DSP 2.1%', 'XRUN 0'].forEach(t => { const g = el('div', 'tm-group'); const [a, b] = t.split(' '); g.append(el('span', 'tm-label', a), el('span', 'tm-val', b)); tmm.append(g); }); tm2.append(tmm, el('div', 'cap', '.top-meter')); row.append(tm2);
  const inp = el('div', 'cell'); const i = el('input', 'cfg-input'); i.value = '48000'; inp.append(i, el('div', 'cap', '.cfg-input')); row.append(inp);
  const hint = el('div', 'cell'); hint.append(el('div', 'hint', 'подсказка'), el('div', 'cap', '.hint')); row.append(hint);
  const toast = el('div', 'cell'); const tw = el('div', 'toast'); tw.style.cssText = 'position:static'; tw.append(el('div', null, 'Сообщение'), el('div', 'err', 'Ошибка')); toast.append(tw, el('div', 'cap', '.toast')); row.append(toast);
  s.append(row);
}

function buildSettings(page) {
  const s = page.section('SETTINGS — CFG и ROUTING', '.set-cfg-col и таблица .patch-table / .xpt.');
  const row = el('div', 'row');
  const cfg = el('div', 'cell'); const col = el('div', 'set-cfg-col'); col.style.cssText = 'width:200px';
  col.append(el('button', 'subtop-add set-cfg-add', '+CHANNEL'));
  const list = el('div', 'set-cfg-list'); ['CH 1', 'CH 2', 'CH 3'].forEach(n => { const it = el('div', 'set-cfg-item', n); it.style.setProperty('--fc', 'var(--a1)'); it.append(el('button', 'set-cfg-del', '×')); list.append(it); });
  col.append(list); cfg.append(col, el('div', 'cap', '.set-cfg-col')); row.append(cfg);
  const pt = el('div', 'cell'); const tbl = el('table', 'patch-table'); tbl.style.cssText = 'border-collapse:collapse';
  const hr = el('tr'); hr.append(el('th', 'rowlbl', 'SRC\\OUT'), el('th', 'patch-colh', 'OUT 1'), el('th', 'patch-colh', 'OUT 2')); tbl.append(hr);
  ['MASTER L', 'MASTER R'].forEach(src => { const tr = el('tr'); tr.append(el('td', 'rowlbl', src)); [true, false].forEach(on => { const td = el('td'); td.append(el('button', 'xpt' + (on ? ' on' : ''))); tr.append(td); }); tbl.append(tr); });
  pt.append(tbl, el('div', 'cap', '.patch-table / .xpt')); row.append(pt);
  s.append(row);
}

// Каркас страницы-каталога.
export function catalogPage(title) {
  document.title = 'MIX.G — ' + title;
  const wrap = el('div', 'cat-wrap');
  const h1 = el('h1');
  h1.innerHTML = '<span>MIX</span><span class="dot">.</span><span class="g">G</span>' +
    `<span style="font-weight:400;font-size:15px;color:var(--faint);margin-left:10px">${title}</span>`;
  wrap.append(h1);
  document.body.append(wrap);
  return {
    root: wrap,
    section(t, note) {
      const s = el('section');
      s.append(el('h2', null, t));
      if (note) s.append(el('p', 'note', note));
      wrap.append(s);
      return s;
    },
  };
}
