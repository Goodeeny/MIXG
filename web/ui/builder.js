/* ==========================================================================
   MIX.G — КОНСТРУКТОР ИНТЕРФЕЙСА.

   Отдельная страница-песочница: палитра элементов слева, вьюпорт 16:9 по
   центру, свойства справа. Элементы можно добавлять, двигать, менять размер,
   удалять, дублировать; раскладка сохраняется в localStorage и в JSON.

   ВАЖНО: координаты хранятся ОТНОСИТЕЛЬНО вьюпорта — в долях 0..1.
   Поэтому та же раскладка в микшере растягивается на весь экран.

   Превью — реальные элементы renderer.js (одна модель с MIX).
   ========================================================================== */

import {
  BLOCK_KINDS, KIND_DEFAULTS, ACCENTS, BINDABLE, makeBlock
} from './layout-model.js';
import { renderBlock } from './renderer.js';

const STORE_KEY = 'mixg.builder.v1';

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

let blocks = [];         // {id, kind, x,y,w,h (доли 0..1), color, bind, props}
let selectedId = null;
let seq = 1;
let viewportEl = null;   // DOM вьюпорта
let zoom = 1;            // масштаб вьюпорта: 0.25..2
let snap = true;         // магнит к сетке (отключаемый)

const $ = (s) => document.querySelector(s);
const canvas = $('#bCanvas');

/* Модуль импортируется в разных контекстах (в т.ч. тестом парсинга).
   Если разметки конструктора нет — ничего не делаем: не трогаем чужой DOM. */
if (!canvas) {
  // no-op: не на странице конструктора
} else {
  initBuilder();
}

function initBuilder() {
const palette = $('#bPalette');
const propsEl = $('#bProps');
const statusEl = $('#bStatus');
let zoomEl = null;

/* --------------------------------------------------------------- Хранилище */

function save() {
  try {
    localStorage.setItem(STORE_KEY, JSON.stringify({ version: 2, blocks, seq }));
    flash('сохранено локально');
  } catch (e) { flash('ошибка сохранения: ' + e.message, true); }
}

function load() {
  try {
    const raw = localStorage.getItem(STORE_KEY);
    if (!raw) return false;
    const d = JSON.parse(raw);
    if (!Array.isArray(d.blocks)) return false;
    blocks = d.blocks.filter(validBlock);
    seq = d.seq || 1;
    for (const b of blocks) {
      const m = /_(\d+)$/.exec(b.id || '');
      if (m) seq = Math.max(seq, Number(m[1]) + 1);
    }
    return true;
  } catch { return false; }
}

/* Блок валиден, если координаты в долях (0..1). Старые «клеточные» —
   конвертируем на ходу, чтобы не терять прежние наработки. */
function validBlock(b) {
  return b && b.kind && typeof b.x === 'number' && typeof b.y === 'number';
}
function normalizeBlock(b) {
  // Если x/y больше 1 — это старый формат в клетках, переводим в доли.
  if (b.x > 1 || b.y > 1 || b.w > 1 || b.h > 1) {
    b.x = b.x / 60; b.w = b.w / 60; b.y = b.y / 90; b.h = b.h / 90;
  }
  b.x = clamp01(b.x); b.y = clamp01(b.y);
  b.w = Math.max(0.02, Math.min(1 - b.x, b.w || 0.1));
  b.h = Math.max(0.02, Math.min(1 - b.y, b.h || 0.1));
  return b;
}
const clamp01 = (v) => Math.max(0, Math.min(1, v));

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

/** Размер по умолчанию в долях вьюпорта (из KIND_DEFAULTS в клетках). */
function defaultSize(kind) {
  const d = KIND_DEFAULTS[kind] || { w: 2, h: 2 };
  return {
    w: Math.max(0.03, d.w / 60),         // 60 клеток ≈ ширина вьюпорта
    h: Math.max(0.03, d.h / 45)          // 45 шагов ≈ высота
  };
}

function addBlock(kind, x, y) {
  const { w, h } = defaultSize(kind);
  if (x == null || y == null) {
    const right = blocks.reduce((m, b) => Math.max(m, b.x + b.w), 0);
    x = blocks.length ? Math.min(1 - w, right + 0.01) : 0.01;
    y = 0.02;
  }
  const b = makeBlock(kind, { x: 0, y: 0, color: ACCENTS[blocks.length % ACCENTS.length] });
  Object.assign(b, { x: clamp01(x), y: clamp01(y), w, h });
  normalizeBlock(b);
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
  copy.x = clamp01(b.x + 0.02);
  copy.y = clamp01(b.y + 0.02);
  normalizeBlock(copy);
  blocks.push(copy);
  selectedId = copy.id;
  render();
  save();
}

/* --------------------------------------------------------------- Отрисовка */

/** Пиксельная геометрия блока внутри текущего вьюпорта. */
function blockPx(b) {
  const rect = viewportEl.getBoundingClientRect();
  return {
    left: b.x * rect.width, top: b.y * rect.height,
    width: b.w * rect.width, height: b.h * rect.height
  };
}

function render() {
  canvas.innerHTML = '';
  viewportEl = document.createElement('div');
  viewportEl.className = 'b-viewport';
  viewportEl.innerHTML = '<div class="b-grid"></div>';
  canvas.appendChild(viewportEl);
  fitViewport();

  for (const b of blocks) {
    normalizeBlock(b);
    // Масштабируем «экран» так, чтобы свёрстанный по клеткам блокStyle
    // давал пиксели вьюпорта: передаём масштаб через временный screen.
    const sc = { rowHeight: 1, gap: 0 };
    const node = renderBlock(sc, b, PREVIEW);
    node.classList.add('b-block');
    if (b.id === selectedId) node.classList.add('sel');
    applyPx(node, b);

    node.addEventListener('pointerdown', (e) => {
      if (e.target.classList.contains('b-resize')) return;
      select(b.id, node);
      startDrag(e, b, node, 'move');
    });
    const handle = document.createElement('div');
    handle.className = 'b-resize';
    handle.addEventListener('pointerdown', (e) => startDrag(e, b, node, 'resize'));
    node.appendChild(handle);
    viewportEl.appendChild(node);
  }

  renderProps();
}

/* Вьюпорт 16:9, вписан в доступную область холста (как экран в микшере),
   умноженный на масштаб (зум для удобства монтажа). */
function fitViewport() {
  if (!viewportEl) return;
  // Базовая область — весь холст; зум >1 делает вьюпорт больше, и холст прокручивается.
  const baseW = canvas.clientWidth - 28;
  const baseH = canvas.clientHeight - 28;
  if (baseW <= 0 || baseH <= 0) return;
  let w = baseW, h = w * 9 / 16;
  if (h > baseH) { h = baseH; w = h * 16 / 9; }
  viewportEl.style.width = Math.round(w * zoom) + 'px';
  viewportEl.style.height = Math.round(h * zoom) + 'px';
  canvas.classList.toggle('zoomed', zoom > 1);
}

function setZoom(z) {
  zoom = Math.max(0.25, Math.min(2, z));
  if (zoomEl) zoomEl.textContent = Math.round(zoom * 100) + '%';
  fitViewport();
  // После изменения размера вьюпорта блоки надо переложить из долей в px.
  if (viewportEl) viewportEl.querySelectorAll('.b-block').forEach(node => {
    const b = blocks.find(x => x.id === node.dataset.blockId);
    if (b) applyPx(node, b);
  });
}

/* Снап доли к сетке (1% по X, 2% по Y) — магнит. */
const STEP_X = 0.01, STEP_Y = 0.02;
function snapX(v) { return snap ? Math.round(v / STEP_X) * STEP_X : v; }
function snapY(v) { return snap ? Math.round(v / STEP_Y) * STEP_Y : v; }

/** blockStyle() работает в «клетках»: здесь кладём напрямую пиксели из долей. */
function applyPx(node, b) {
  const p = blockPx(b);
  node.style.left = p.left + 'px';
  node.style.top = p.top + 'px';
  node.style.width = p.width + 'px';
  node.style.height = p.height + 'px';
}

function select(id, node) {
  selectedId = id;
  viewportEl.querySelectorAll('.b-block.sel').forEach(e => e.classList.remove('sel'));
  if (node) node.classList.add('sel');
  renderProps();
}

/* --------------------------------------------------------------- Драг/ресайз */

function startDrag(e, b, node, mode) {
  e.preventDefault();
  const rect = viewportEl.getBoundingClientRect();
  const start = { mx: e.clientX, my: e.clientY, x: b.x, y: b.y, w: b.w, h: b.h, rect };
  const pid = e.pointerId;

  const move = (ev) => {
    const dx = (ev.clientX - start.mx) / start.rect.width;
    const dy = (ev.clientY - start.my) / start.rect.height;
    if (mode === 'move') {
      b.x = clamp01(snapX(start.x + dx));
      b.y = clamp01(snapY(start.y + dy));
      if (b.x + b.w > 1) b.x = clamp01(1 - b.w);
      if (b.y + b.h > 1) b.y = clamp01(1 - b.h);
    } else {
      b.w = Math.max(0.02, Math.min(1 - b.x, snapX(start.w + dx)));
      b.h = Math.max(0.02, Math.min(1 - b.y, snapY(start.h + dy)));
    }
    applyPx(node, b);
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

/** Поле геометрии в процентах (доли × 100). */
function pctInput(value, onInput, min = 0, max = 100) {
  const i = document.createElement('input');
  i.type = 'number';
  i.min = String(min); i.max = String(max); i.step = '1';
  i.value = String(Math.round(value * 100));
  i.addEventListener('input', () => {
    onInput(clamp01((Number(i.value) || 0) / 100));
  });
  return i;
}

const refs = {};

function renderProps() {
  propsEl.innerHTML = '';
  refs.x = refs.y = refs.w = refs.h = null;
  const b = blocks.find(x => x.id === selectedId);
  if (!b) {
    propsEl.appendChild(Object.assign(document.createElement('div'),
      { className: 'b-empty', textContent: 'Выберите элемент на холсте' }));
    return;
  }

  const head = document.createElement('div');
  head.className = 'b-head';
  head.innerHTML = `<b>${BLOCK_KINDS[b.kind]?.label || b.kind}</b><code>${b.kind}</code>`;
  propsEl.appendChild(head);

  const geo = document.createElement('div');
  geo.className = 'b-row';
  refs.x = pctInput(b.x, v => { b.x = v; reflow(b); });
  refs.y = pctInput(b.y, v => { b.y = v; reflow(b); });
  refs.w = pctInput(b.w, v => { b.w = Math.max(0.02, v); reflow(b); });
  refs.h = pctInput(b.h, v => { b.h = Math.max(0.02, v); reflow(b); });
  geo.append(field('X %', refs.x), field('Y %', refs.y),
             field('Ш %', refs.w), field('В %', refs.h));
  propsEl.appendChild(geo);

  const sw = document.createElement('div');
  sw.className = 'b-swatches';
  for (const c of ACCENTS) {
    const d = document.createElement('button');
    d.className = 'b-swatch' + (b.color === c ? ' on' : '');
    d.style.background = `var(${c})`;
    d.addEventListener('click', () => { b.color = c; render(); save(); });
    sw.appendChild(d);
  }
  propsEl.appendChild(field('Цвет', sw));

  if ('text' in (b.props || {}) || ['button', 'toggle', 'label'].includes(b.kind)) {
    const t = document.createElement('input');
    t.type = 'text';
    t.value = b.props?.text ?? '';
    t.addEventListener('input', () => { b.props = b.props || {}; b.props.text = t.value; render(); });
    t.addEventListener('change', save);
    propsEl.appendChild(field('Подпись', t));
  }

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

  const acts = document.createElement('div');
  acts.className = 'b-actions';
  const dup = document.createElement('button'); dup.textContent = 'Дублировать'; dup.className = 'b-btn';
  dup.addEventListener('click', duplicateSelected);
  const del = document.createElement('button'); del.textContent = 'Удалить'; del.className = 'b-btn danger';
  del.addEventListener('click', removeSelected);
  acts.append(dup, del);
  propsEl.appendChild(acts);
}

function reflow(b) { normalizeBlock(b); render(); }

function syncPropsPosition() {
  const b = blocks.find(x => x.id === selectedId);
  if (!b) return;
  if (refs.x) refs.x.value = String(Math.round(b.x * 100));
  if (refs.y) refs.y.value = String(Math.round(b.y * 100));
  if (refs.w) refs.w.value = String(Math.round(b.w * 100));
  if (refs.h) refs.h.value = String(Math.round(b.h * 100));
}

/* --------------------------------------------------------------- Экспорт */

function exportJSON() {
  const text = JSON.stringify({ version: 2, viewport: '16:9', blocks }, null, 2);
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
      blocks = d.blocks.filter(validBlock).map(normalizeBlock);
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

/* --------------------------------------------------------------- События */

canvas.addEventListener('dragover', (e) => { e.preventDefault(); e.dataTransfer.dropEffect = 'copy'; });
canvas.addEventListener('drop', (e) => {
  e.preventDefault();
  const kind = e.dataTransfer.getData('text/kind');
  if (!kind || !viewportEl) return;
  const r = viewportEl.getBoundingClientRect();
  const x = (e.clientX - r.left) / r.width;
  const y = (e.clientY - r.top) / r.height;
  addBlock(kind, x, y);
});

canvas.addEventListener('pointerdown', (e) => {
  if (e.target === canvas || e.target.classList.contains('b-grid') ||
      e.target === viewportEl) {
    selectedId = null;
    viewportEl?.querySelectorAll('.b-block.sel').forEach(x => x.classList.remove('sel'));
    renderProps();
  }
});

window.addEventListener('keydown', (e) => {
  if (e.target.tagName === 'INPUT' || e.target.tagName === 'SELECT') return;
  if (e.key === 'Delete' || e.key === 'Backspace') { removeSelected(); e.preventDefault(); }
  if (e.key === 'Escape') {
    selectedId = null;
    viewportEl?.querySelectorAll('.b-block.sel').forEach(x => x.classList.remove('sel'));
    renderProps();
  }
});

// При изменении размера окна вьюпорт меняет пиксели — перекладываем блоки.
window.addEventListener('resize', () => {
  if (!viewportEl) return;
  fitViewport();
  viewportEl.querySelectorAll('.b-block').forEach(node => {
    const b = blocks.find(x => x.id === node.dataset.blockId);
    if (b) applyPx(node, b);
  });
});

/* --------------------------------------------------------------- Старт */

buildPalette();
load();
zoomEl = $('#bZoomVal');
setZoom(1);
render();

/* ---------- Зум вьюпорта ---------- */
$('#bZoomIn').addEventListener('click', () => setZoom(zoom + 0.1));
$('#bZoomOut').addEventListener('click', () => setZoom(zoom - 0.1));
$('#bZoomFit').addEventListener('click', () => setZoom(1));

/* ---------- Магнит к сетке ---------- */
const snapChk = $('#bSnap');
snapChk.checked = snap;
snapChk.addEventListener('change', () => {
  snap = snapChk.checked;
  flash(snap ? 'магнит включён' : 'магнит выключен');
});

/* Ctrl + / Ctrl − — зум. */
window.addEventListener('keydown', (e) => {
  if (!(e.ctrlKey || e.metaKey)) return;
  if (e.key === '=' || e.key === '+') { setZoom(zoom + 0.1); e.preventDefault(); }
  if (e.key === '-') { setZoom(zoom - 0.1); e.preventDefault(); }
  if (e.key === '0') { setZoom(1); e.preventDefault(); }
});

$('#bSave').addEventListener('click', save);
$('#bExport').addEventListener('click', exportJSON);
$('#bImport').addEventListener('change', (e) => {
  if (e.target.files?.[0]) importJSON(e.target.files[0]);
  e.target.value = '';
});
$('#bClear').addEventListener('click', clearAll);
} // initBuilder
