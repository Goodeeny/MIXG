/* ==========================================================================
   MIX.G — КОНСТРУКТОР ИНТЕРФЕЙСА.

   Отдельная страница-песочница: палитра элементов слева, холст по центру,
   свойства справа. Элементы можно добавлять, двигать (драг), менять размер
   (уголок), удалять, дублировать; раскладка сохраняется в localStorage,
   экспортируется/импортируется в JSON.

   Модель и рендеринг — те же, что в MIX (layout-model.js / renderer.js):
   конструктор не плодит дубликатов, а превью показывает реальные элементы.
   ========================================================================== */

import {
  BLOCK_KINDS, KIND_DEFAULTS, ACCENTS, BINDABLE, clampBlock, makeBlock,
  gridX, gridY
} from './layout-model.js';
import { renderBlock } from './renderer.js';

/* Псевдо-экран: нужен blockStyle()/gridX(). Сетка 24px, шаг по вертикали 8px —
   плотнее, чем в стрипе: конструктор свободный, не шаблон полосы. */
const SCREEN = { rowHeight: 6, gap: 2 };

const STORE_KEY = 'mixg.builder.v1';

/* Предпросмотр без звука: элементы получают нейтральные значения. */
const PREVIEW = {
  scope: 'template',
  zone: 'builder',
  value: (p) => (p === 'pan' ? 0.15 : p === 'faderDb' || p === 'send' ? -12 : 0.4),
  state: () => false,
  set: () => {},
  toggle: () => {},
  level: () => 0.62,
  levelL: () => 0.58,
  levelR: () => 0.66,
  title: () => 'CH 1',
  titleColor: () => 'var(--a1)'
};

let blocks = [];
let selectedId = null;
let seq = 1;

const $ = (s) => document.querySelector(s);
const canvas = $('#bCanvas');
const palette = $('#bPalette');
const propsEl = $('#bProps');
const statusEl = $('#bStatus');

/* --------------------------------------------------------------- Хранилище */

function save() {
  try {
    localStorage.setItem(STORE_KEY, JSON.stringify({ version: 1, blocks, seq }));
    flash('сохранено локально');
  } catch (e) { flash('ошибка сохранения: ' + e.message, true); }
}

function load() {
  try {
    const raw = localStorage.getItem(STORE_KEY);
    if (!raw) return false;
    const d = JSON.parse(raw);
    if (!Array.isArray(d.blocks)) return false;
    blocks = d.blocks;
    seq = d.seq || 1;
    for (const b of blocks) {
      const m = /_(\d+)$/.exec(b.id || '');
      if (m) seq = Math.max(seq, Number(m[1]) + 1);
    }
    return true;
  } catch { return false; }
}

function newId(kind) { return `${kind}_${seq++}`; }

let flashTimer = null;
function flash(msg, isErr = false) {
  statusEl.textContent = msg;
  statusEl.classList.toggle('err', isErr);
  clearTimeout(flashTimer);
  flashTimer = setTimeout(() => { statusEl.textContent = ''; }, 2200);
}

/* --------------------------------------------------------------- Палитра */

function buildPalette() {
  palette.innerHTML = '';
  for (const [kind, def] of Object.entries(BLOCK_KINDS)) {
    const btn = document.createElement('button');
    btn.className = 'pal-item';
    btn.dataset.kind = kind;
    btn.innerHTML = `<span class="pal-label">${def.label}</span><span class="pal-kind">${kind}</span>`;
    btn.draggable = true;
    btn.addEventListener('click', () => addBlock(kind));
    btn.addEventListener('dragstart', (e) => {
      e.dataTransfer.setData('text/kind', kind);
      e.dataTransfer.effectAllowed = 'copy';
    });
    palette.appendChild(btn);
  }
}

/* --------------------------------------------------------------- Действия */

function addBlock(kind, x, y) {
  // Без явной координаты — в первую свободную «полосу» справа от крайнего
  // блока, чтобы новые элементы не ложились друг на друга.
  if (x == null || y == null) {
    const right = blocks.reduce((m, b) => Math.max(m, b.x + b.w), 0);
    x = blocks.length ? right + 1 : 0;
    y = 0;
  }
  const b = makeBlock(kind, {
    x, y,
    color: ACCENTS[(blocks.length) % ACCENTS.length]
  });
  clampBlock(SCREEN, b);
  blocks.push(b);
  selectedId = b.id;
  render();
  save();
}

function removeSelected() {
  if (!selectedId) return;
  blocks = blocks.filter(b => b.id !== selectedId);
  selectedId = null;
  render();
  save();
}

function duplicateSelected() {
  const b = blocks.find(x => x.id === selectedId);
  if (!b) return;
  const copy = JSON.parse(JSON.stringify(b));
  copy.id = newId(b.kind);
  copy.x = b.x + 1;
  copy.y = b.y + 1;
  clampBlock(SCREEN, copy);
  blocks.push(copy);
  selectedId = copy.id;
  render();
  save();
}

/* --------------------------------------------------------------- Отрисовка */

function render() {
  canvas.innerHTML = '';
  const grid = document.createElement('div');
  grid.className = 'b-grid';
  canvas.appendChild(grid);

  for (const b of blocks) {
    const node = renderBlock(SCREEN, b, PREVIEW);
    node.classList.add('b-block');
    if (b.id === selectedId) node.classList.add('sel');

    node.addEventListener('pointerdown', (e) => {
      if (e.target.classList.contains('b-resize')) return;
      select(b.id, node);
      startDrag(e, b, node, 'move');
    });

    const handle = document.createElement('div');
    handle.className = 'b-resize';
    handle.addEventListener('pointerdown', (e) => startDrag(e, b, node, 'resize'));
    node.appendChild(handle);

    canvas.appendChild(node);
  }
  renderProps();
}

function select(id, node) {
  selectedId = id;
  canvas.querySelectorAll('.b-block.sel').forEach(e => e.classList.remove('sel'));
  if (node) node.classList.add('sel');
  renderProps();
}

/* --------------------------------------------------------------- Драг/ресайз */

function startDrag(e, b, node, mode) {
  e.preventDefault();
  const cw = gridX(SCREEN), chh = gridY(SCREEN);
  const start = { mx: e.clientX, my: e.clientY, x: b.x, y: b.y, w: b.w, h: b.h };
  const pid = e.pointerId;

  const move = (ev) => {
    const dx = Math.round((ev.clientX - start.mx) / cw);
    const dy = Math.round((ev.clientY - start.my) / chh);
    if (mode === 'move') {
      b.x = Math.max(0, start.x + dx);
      b.y = Math.max(0, start.y + dy);
    } else {
      b.w = Math.max(1, start.w + dx);
      b.h = Math.max(1, start.h + dy);
    }
    clampBlock(SCREEN, b);
    node.style.left = b.x * cw + 'px';
    node.style.top = b.y * chh + 'px';
    node.style.width = b.w * cw + 'px';
    node.style.height = b.h * chh + 'px';
    syncPropsPosition();
  };
  const up = () => {
    window.removeEventListener('pointermove', move);
    window.removeEventListener('pointerup', up);
    render();
    save();
  };
  window.addEventListener('pointermove', move);
  window.addEventListener('pointerup', up);
  e.stopPropagation();
}

/* --------------------------------------------------------------- Свойства */

function field(label, node) {
  const w = document.createElement('label');
  w.className = 'b-field';
  const s = document.createElement('span');
  s.textContent = label;
  w.append(s, node);
  return w;
}

function numInput(value, onInput, min = 0) {
  const i = document.createElement('input');
  i.type = 'number';
  i.min = String(min);
  i.value = String(value);
  i.addEventListener('input', () => onInput(Number(i.value) || 0));
  return i;
}

const posRefs = {};   // поля x/y/w/h для живого обновления при драге

function renderProps() {
  propsEl.innerHTML = '';
  posRefs.x = posRefs.y = posRefs.w = posRefs.h = null;
  const b = blocks.find(x => x.id === selectedId);
  if (!b) {
    propsEl.appendChild(Object.assign(document.createElement('div'), {
      className: 'b-empty', textContent: 'Выберите элемент на холсте'
    }));
    return;
  }

  const head = document.createElement('div');
  head.className = 'b-head';
  head.innerHTML = `<b>${BLOCK_KINDS[b.kind]?.label || b.kind}</b><code>${b.kind}</code>`;
  propsEl.appendChild(head);

  // Геометрия
  const geo = document.createElement('div');
  geo.className = 'b-row';
  posRefs.x = numInput(b.x, v => { b.x = Math.max(0, v); clampBlock(SCREEN, b); render(); save(); });
  posRefs.y = numInput(b.y, v => { b.y = Math.max(0, v); clampBlock(SCREEN, b); render(); save(); });
  posRefs.w = numInput(b.w, v => { b.w = Math.max(1, v); clampBlock(SCREEN, b); render(); save(); }, 1);
  posRefs.h = numInput(b.h, v => { b.h = Math.max(1, v); clampBlock(SCREEN, b); render(); save(); }, 1);
  geo.append(field('X', posRefs.x), field('Y', posRefs.y),
             field('Ш', posRefs.w), field('В', posRefs.h));
  propsEl.appendChild(geo);

  // Цвет акцента
  const sw = document.createElement('div');
  sw.className = 'b-swatches';
  for (const c of ACCENTS) {
    const d = document.createElement('button');
    d.className = 'b-swatch' + (b.color === c ? ' on' : '');
    d.style.background = `var(${c})`;
    d.title = c;
    d.addEventListener('click', () => { b.color = c; render(); save(); });
    sw.appendChild(d);
  }
  propsEl.appendChild(field('Цвет', sw));

  // Подпись (для кнопки/тумблера/подписи)
  if ('text' in (b.props || {}) || ['button', 'toggle', 'label'].includes(b.kind)) {
    const t = document.createElement('input');
    t.type = 'text';
    t.value = b.props?.text ?? '';
    t.addEventListener('input', () => { b.props = b.props || {}; b.props.text = t.value; render(); });
    t.addEventListener('change', save);
    propsEl.appendChild(field('Подпись', t));
  }

  // Привязка к параметру (для элементы, которые умеют)
  const allowed = BINDABLE[b.kind] || [];
  if (allowed.length) {
    const sel = document.createElement('select');
    const none = document.createElement('option');
    none.value = ''; none.textContent = '— не привязан —';
    sel.appendChild(none);
    for (const p of allowed) {
      const o = document.createElement('option');
      o.value = p; o.textContent = p;
      if (b.bind?.param === p) o.selected = true;
      sel.appendChild(o);
    }
    sel.addEventListener('change', () => {
      b.bind = sel.value ? { target: 'channel', param: sel.value } : null;
      render(); save();
    });
    propsEl.appendChild(field('Привязка', sel));
  }

  // Действия
  const acts = document.createElement('div');
  acts.className = 'b-actions';
  const dup = document.createElement('button'); dup.textContent = 'Дублировать'; dup.className = 'b-btn';
  dup.addEventListener('click', duplicateSelected);
  const del = document.createElement('button'); del.textContent = 'Удалить'; del.className = 'b-btn danger';
  del.addEventListener('click', removeSelected);
  acts.append(dup, del);
  propsEl.appendChild(acts);
}

function syncPropsPosition() {
  const b = blocks.find(x => x.id === selectedId);
  if (!b) return;
  for (const k of ['x', 'y', 'w', 'h']) if (posRefs[k]) posRefs[k].value = String(b[k]);
}

/* --------------------------------------------------------------- Экспорт */

function exportJSON() {
  const text = JSON.stringify({ version: 1, blocks }, null, 2);
  const blob = new Blob([text], { type: 'application/json' });
  const a = document.createElement('a');
  a.href = URL.createObjectURL(blob);
  a.download = 'mixg-layout.json';
  a.click();
  setTimeout(() => URL.revokeObjectURL(a.href), 1000);
  flash('экспортировано в mixg-layout.json');
}

function importJSON(file) {
  const r = new FileReader();
  r.onload = () => {
    try {
      const d = JSON.parse(String(r.result));
      if (!Array.isArray(d.blocks)) throw new Error('нет поля blocks');
      blocks = d.blocks;
      selectedId = null;
      render(); save();
      flash('импортировано: ' + blocks.length + ' элем.');
    } catch (e) { flash('импорт: ' + e.message, true); }
  };
  r.readAsText(file);
}

function clearAll() {
  if (!confirm('Очистить холст?')) return;
  blocks = []; selectedId = null;
  render(); save();
}

/* --------------------------------------------------------------- Холст: drop */

canvas.addEventListener('dragover', (e) => { e.preventDefault(); e.dataTransfer.dropEffect = 'copy'; });
canvas.addEventListener('drop', (e) => {
  e.preventDefault();
  const kind = e.dataTransfer.getData('text/kind');
  if (!kind) return;
  const r = canvas.getBoundingClientRect();
  const x = Math.max(0, Math.floor((e.clientX - r.left) / gridX(SCREEN)));
  const y = Math.max(0, Math.floor((e.clientY - r.top) / gridY(SCREEN)));
  addBlock(kind, x, y);
});

// Клик по пустому месту — снять выделение.
canvas.addEventListener('pointerdown', (e) => {
  if (e.target === canvas || e.target.classList.contains('b-grid')) {
    selectedId = null;
    canvas.querySelectorAll('.b-block.sel').forEach(x => x.classList.remove('sel'));
    renderProps();
  }
});

window.addEventListener('keydown', (e) => {
  if (e.target.tagName === 'INPUT' || e.target.tagName === 'SELECT') return;
  if (e.key === 'Delete' || e.key === 'Backspace') { removeSelected(); e.preventDefault(); }
  if (e.key === 'Escape') {
    selectedId = null;
    canvas.querySelectorAll('.b-block.sel').forEach(x => x.classList.remove('sel'));
    renderProps();
  }
});

/* --------------------------------------------------------------- Старт */

buildPalette();
if (!load()) { /* пустой холст при первом запуске */ }
render();

$('#bSave').addEventListener('click', save);
$('#bExport').addEventListener('click', exportJSON);
$('#bImport').addEventListener('change', (e) => {
  if (e.target.files?.[0]) importJSON(e.target.files[0]);
  e.target.value = '';
});
$('#bClear').addEventListener('click', clearAll);
