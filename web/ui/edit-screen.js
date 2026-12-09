/* ==========================================================================
   MIX.G — режим EDIT (окно редактирования активного канала/шины).

   Устроено так:
     ┌ вкладки: CFG · СЛОТ1 · … · СЛОТn ───────────────┐
     │ большой стрип активного канала (шаблон этой зоны) │
     ├───────────────────────────────────────────────────┤
     │ лента остальных каналов/шин — клик переключает    │
     └───────────────────────────────────────────────────┘

   Содержимое вкладки:
     CFG    — имя, цвет, вход/выход, ассинг в сабгруппы, пре/пост, фаза, trim
     СЛОТn  — плагин слота; пустой слот → «выбрать плагин» + «Пропустить»
   ========================================================================== */

import { renderStrip, renderBlock, drawKnob } from './renderer.js';
import { templateFor } from './layout-model.js';
import { renderEq8 } from './native-eq8.js';
import { renderGate } from './native-gate.js';
import { renderAmpForge } from './native-ampforge.js';
import { renderLsp } from './native-lsp.js';
import { renderLspEq } from './native-lspeq.js';
import { renderLspGraphicEq } from './native-lspgeq.js';
import { renderLspMb } from './native-lspmb.js';
import { renderCalf } from './native-calf.js';
import { renderDragonfly, renderDragonflyGeneric } from './native-dragonfly.js';
import { makeKnob, KNOB_SIZE } from './native-controls.js';

const el = (tag, cls, html) => {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  if (html != null) e.innerHTML = html;
  return e;
};

const cssColor = (name) => getComputedStyle(document.documentElement)
  .getPropertyValue(name).trim() || '#4fc3f7';

/* ---------- Нативные ядра: фиксированный UI (решение A) ---------- */
const NATIVE_UI = {
  eq8:  { label: 'EQ8',       knobs: [
    ['FREQ', 20, 20000, 1000, true], ['GAIN', -18, 18, 0], ['Q', 0.1, 18, 1.0, true],
    ['FREQ', 20, 20000, 2500, true], ['GAIN', -18, 18, 0], ['Q', 0.1, 18, 1.0, true]
  ]},
  gate: { label: 'Gate',      knobs: [
    ['THR', -80, 0, -40], ['RANGE', 0, 96, 60], ['ATTACK', 0.1, 200, 1, true],
    ['RELEASE', 1, 2000, 120, true], ['HOLD', 0, 500, 0], ['ZONE', 0, 1, 0]
  ]},
  comp: { label: 'Compressor', knobs: [
    ['THR', -60, 0, -18], ['RATIO', 1, 20, 4], ['ATTACK', 0.1, 200, 10, true],
    ['RELEASE', 1, 2000, 120, true], ['KNEE', 0, 30, 6], ['MAKEUP', 0, 24, 0]
  ]},
  delay:{ label: 'Delay',     knobs: [['TIME', 0, 2000, 250, true]] },
  // Delay FX: time, feedback, mix, mode(0..3: stereo/ping-pong/LR/RL), damp, width.
  delayfx:{ label: 'Delay FX', knobs: [
    ['TIME', 1, 2000, 300, true], ['FEEDBK', 0, 0.95, 0.3], ['MIX', 0, 1, 0.3],
    ['MODE', 0, 3, 0], ['DAMP', 0, 1, 0], ['WIDTH', 0, 1, 1]
  ]},
  // Reverb: size, decay(s), damping, predelay(ms), width, mix, type(0..3).
  reverb:{ label: 'Reverb',  knobs: [
    ['SIZE', 0, 1, 0.5], ['DECAY', 0.2, 20, 2, true], ['DAMP', 0, 1, 0.5],
    ['PREDLY', 0, 200, 0, true], ['WIDTH', 0, 1, 1], ['MIX', 0, 1, 0.3], ['TYPE', 0, 3, 1]
  ]},
  // AmpForge: ключевые ручки (gain/drive/EQ/level + эффекты). Порядок индексов
  // — как в AmpForge.h (kInputGain=0 … kReverbMix=34). Берём самое полезное.
  ampforge:{ label: 'AmpForge', knobs: [
    ['INPUT', -24, 24, 0, false, 0], ['DRIVE', 0, 36, 0, false, 17], ['BASS', -12, 12, 0, false, 18],
    ['MID', -12, 12, 0, false, 19], ['TREBLE', -12, 12, 0, false, 20], ['VOL', -24, 12, 0, false, 21],
    ['PRES', 0, 12, 0, false, 22], ['DLY MIX', 0, 1, 0.3, false, 30], ['REV MIX', 0, 1, 0.3, false, 34]
  ]}
};

/* ---------- Типы контролов для параметров CLAP ----------
   Плагин отдаёт min/max и флаги clap.param-info. По ним выбираем виджет:
     readonly            → индикатор (только чтение)
     bypass / bool        → тумблер (вкл/выкл)
     stepped + enum       → список значений (select)
     continuous           → ползунок (с двойным кликом→дефолт)
   Это основа UI-конструктора плагина: у каждого параметра есть тип
   контроллера, который пользователь сможет переопределить (knob/slider/…). */
const CLAP_FLAG = {
  STEPPED: 1 << 0, PERIODIC: 1 << 1, HIDDEN: 1 << 2, READONLY: 1 << 3,
  BYPASS: 1 << 4, MODULATABLE: 1 << 5, MODULATED: 1 << 6, REQUIRES_PROCESS: 1 << 7,
  ENUM: 1 << 8
};

function clapControlType(p) {
  const f = p.flags | 0;
  if (f & CLAP_FLAG.READONLY) return 'readonly';
  if (f & CLAP_FLAG.BYPASS) return 'toggle';
  const isBool = (f & CLAP_FLAG.STEPPED) && (p.min === 0 && p.max === 1);
  if (isBool && !(f & CLAP_FLAG.ENUM)) return 'toggle';
  if (f & CLAP_FLAG.ENUM) return 'enum';
  if (f & CLAP_FLAG.STEPPED) return 'stepper';
  return 'slider';
}

// Построить элемент управления по типу. Возвращает { el, val }.
function buildClapControl(p, onParam) {
  const type = clapControlType(p);
  const val = el('span', 'clap-val');

  if (type === 'readonly') {
    val.textContent = fmtParam(p.value);
    const box = el('span', 'clap-ro', '—');
    return { el: box, val };
  }

  if (type === 'toggle') {
    val.textContent = '';
    const tg = el('button', 'clap-toggle' + (p.value >= 0.5 ? ' on' : ''), 'ON/OFF');
    tg.addEventListener('click', () => {
      const v = tg.classList.contains('on') ? p.min : p.max;
      tg.classList.toggle('on');
      onParam?.(v);
    });
    return { el: tg, val };
  }

  if (type === 'enum') {
    val.textContent = '';
    const sel = el('select', 'clap-select');
    for (let i = Math.round(p.min); i <= Math.round(p.max); ++i) {
      const o = el('option', null, `${i}`); o.value = String(i); sel.appendChild(o);
    }
    sel.value = String(Math.round(p.value));
    sel.addEventListener('change', () => onParam?.(Number(sel.value)));
    return { el: sel, val };
  }

  // stepper и slider — числовой ввод/ползунок.
  const range = el('input', 'clap-range');
  range.type = 'range';
  range.min = String(p.min); range.max = String(p.max);
  range.step = (type === 'stepper')
    ? '1'
    : String((p.max - p.min) / 1000 || 0.001);
  range.value = String(p.value);

  const committed = () => {
    const v = Number(range.value);
    val.textContent = fmtParam(v);
    onParam?.(v);
  };
  val.textContent = fmtParam(p.value);
  range.addEventListener('input', () => { val.textContent = fmtParam(Number(range.value)); });
  range.addEventListener('change', committed);
  range.addEventListener('dblclick', () => { range.value = String(p.def); committed(); });
  return { el: range, val };
}

/* ---------- Карточка CLAP-плагина ----------
   Внешний плагин не отдаёт макет: строим универсальный список параметров
   из /api/slot/params (имя/диапазон/текущее значение). UI-конструктор (решение C)
   позже заменит этот список своей раскладкой на те же параметры. */
function clapPluginCard(item, slotIdx, kind, { onParam, onBypass, bypass, fetchParams }) {
  const card = el('div', 'slot-card clap' + (bypass ? ' bypassed' : ''));
  const head = el('div', 'slot-head');
  const title = el('span', 'slot-name', 'CLAP');
  const tag = el('span', 'slot-tag', 'внешний');
  const bypassBtn = el('button', 'slot-bypass' + (bypass ? ' on' : ''), 'BYPASS');
  if (onBypass) bypassBtn.addEventListener('click', () => onBypass(!bypass));
  else bypassBtn.disabled = true;
  head.append(title, tag, bypassBtn);

  const body = el('div', 'clap-params');
  body.appendChild(el('div', 'clap-loading', 'Загрузка параметров…'));
  card.append(head, body);

  if (!fetchParams) return card;

  fetchParams(item, slotIdx, kind).then(params => {
    if (!card.isConnected) return;
    title.textContent = item.name ? `${item.name}` : 'CLAP';
    body.innerHTML = '';
    if (!params.length) {
      body.appendChild(el('div', 'clap-loading',
        'Параметры недоступны: плагин не загружен или его нет на диске.'));
      return;
    }

    const search = el('input', 'clap-search');
    search.placeholder = `Фильтр по имени… (${params.length})`;
    body.appendChild(search);

    const list = el('div', 'clap-list');
    body.appendChild(list);

    const rows = [];
    const renderRows = (filter = '') => {
      list.innerHTML = '';
      rows.length = 0;
      const q = filter.trim().toLowerCase();
      for (const p of params) {
        if (q && !p.name.toLowerCase().includes(q)) continue;
        const row = el('div', 'clap-row');
        const name = el('span', 'clap-name', p.name);
        name.title = `id ${p.id} · ${p.min}…${p.max} · тип ${clapControlType(p)}`;

        const ctrl = buildClapControl(p, v => onParam?.(p.index, v));
        row.append(name, ctrl.el, ctrl.val);
        list.appendChild(row);
        rows.push({ p, row });
      }
      if (!list.children.length) list.appendChild(el('div', 'clap-loading', 'Ничего не найдено'));
    };

    search.addEventListener('input', () => renderRows(search.value));
    renderRows();
  }).catch(err => {
    if (!card.isConnected) return;
    body.innerHTML = '';
    body.appendChild(el('div', 'clap-loading', 'Ошибка: ' + (err?.message || err)));
  });

  return card;
}

const fmtParam = v => Math.abs(v) >= 1000 ? v.toFixed(0)
  : Math.abs(v) >= 10 ? v.toFixed(1) : v.toFixed(2);

/* ---------- Карточка нативного плагина (фиксированный UI) ----------
   Ручки живые: значения берутся из модели (slot.values) и пишутся в движок
   через onParam(index, value). Если их нет — рисуем дефолты только для чтения. */
function nativePluginCard(type, { slot, onParam, onBypass } = {}) {
  const ui = NATIVE_UI[type];
  const card = el('div', 'slot-card native' + (slot?.bypass ? ' bypassed' : ''));
  const head = el('div', 'slot-head');
  const bypassBtn = el('button', 'slot-bypass' + (slot?.bypass ? ' on' : ''), 'BYPASS');
  if (onBypass) {
    bypassBtn.title = 'Включить/выключить обработку (не меняя ручки)';
    bypassBtn.addEventListener('click', () => onBypass(!slot?.bypass));
  } else {
    bypassBtn.disabled = true;
  }
  head.append(
    el('span', 'slot-name', ui?.label || type),
    el('span', 'slot-tag', 'нативный'),
    bypassBtn
  );
  card.appendChild(head);

  const values = slot?.values || [];
  const grid = el('div', 'knob-grid');
  (ui?.knobs || []).forEach(([name, min, max, def, log, pin], i) => {
    // pin — явный индекс параметра в дескрипторе (если ручки не совпадают
    // с порядком параметров, напр. AmpForge). Иначе — позиция в гриде.
    const paramIdx = (pin !== undefined && pin !== null) ? pin : i;
    const w = el('div', 'mini-knob');
    const cv = el('canvas', 'mini-knob-cv');
    const lab = el('div', 'mini-knob-lab', name);
    const val = el('div', 'mini-knob-val');
    w.append(cv, lab, val);
    grid.appendChild(w);

    const toNorm = x => log
      ? Math.log(Math.max(min, x) / min) / Math.log(max / min)
      : (x - min) / (max - min);
    const fromNorm = n => log
      ? min * Math.pow(max / min, n)
      : min + n * (max - min);

    // Реальное значение из модели, иначе — дефолт макета.
    let cur = values[paramIdx] !== undefined ? values[paramIdx] : def;
    const paint = () => {
      drawKnob(cv, { size: 64, n: Math.max(0, Math.min(1, toNorm(cur))),
                     color: cssColor('--a2') });
      val.textContent = Math.abs(cur) >= 100 ? cur.toFixed(0) : cur.toFixed(1);
    };
    requestAnimationFrame(paint);

    if (!onParam) return;      // только просмотр

    const cvWrap = cv;
    cvWrap.style.cursor = 'ns-resize';
    cvWrap.style.touchAction = 'none';
    let dragStart = null;
    const onMove = (e) => {
      if (!dragStart || (dragStart.id !== undefined && e.pointerId !== undefined && e.pointerId !== dragStart.id)) return;
      // 200 px по вертикали = вся шкала; Shift — точная подстройка.
      const scale = e.shiftKey ? 1000 : 200;
      const n = Math.max(0, Math.min(1, dragStart.norm + (dragStart.y - e.clientY) / scale));
      cur = fromNorm(n);
      paint();
      onParam(paramIdx, cur);
    };
    const onUp = () => {
      if (!dragStart) return; dragStart = null;
      window.removeEventListener('pointermove', onMove);
      window.removeEventListener('pointerup', onUp);
      window.removeEventListener('pointercancel', onUp);
    };
    cvWrap.addEventListener('pointerdown', e => {
      if (e.button !== 0 && e.button !== undefined) return;
      e.preventDefault();
      dragStart = { y: e.clientY, norm: toNorm(cur), id: e.pointerId };
      window.addEventListener('pointermove', onMove);
      window.addEventListener('pointerup', onUp);
      window.addEventListener('pointercancel', onUp);
    });
  });
  card.appendChild(grid);
  return card;
}

/* ---------- Нативный генератор сигналов ----------
   Источники: белый шум, розовый шум, 4 синусоиды. Параметры в порядке
   дескриптора (genDesc): white[on,level], pink[on,level], sineN[freq,on,level].
   У каждого источника — чекбокс вкл + слайдер уровня; у синусоид ещё кноб частоты. */
function renderGenerator(slot, { onParam, onBypass } = {}) {
  const values = slot?.values || [];
  const val = (i, def) => values[i] !== undefined ? values[i] : def;

  const card = el('div', 'slot-card native gen-card' + (slot?.bypass ? ' bypassed' : ''));
  const head = el('div', 'slot-head');
  const bypassBtn = el('button', 'slot-bypass' + (slot?.bypass ? ' on' : ''), 'BYPASS');
  if (onBypass) bypassBtn.addEventListener('click', () => onBypass(!slot?.bypass));
  else bypassBtn.disabled = true;
  head.append(el('span', 'slot-name', 'Generator'), el('span', 'slot-tag', 'нативный'), bypassBtn);
  card.appendChild(head);

  const body = el('div', 'gen-body');
  const setP = (i, v) => onParam?.(i, v);

  // Уровень — КНОБ 0..100% (в движок уходит 0..1).
  const levelKnob = (idx, def) => makeKnob({
    min: 0, max: 100, value: Math.round(val(idx, def) * 100), label: 'уров.', unit: "%", size: KNOB_SIZE,
    onChange: (v) => setP(idx, v / 100)
  });

  // Чекбокс вкл/выкл.
  const checkbox = (idx, def) => {
    const c = el('label', 'gen-chk');
    const inp = el('input'); inp.type = 'checkbox'; inp.checked = val(idx, def) >= 0.5;
    inp.addEventListener('change', () => setP(idx, inp.checked ? 1 : 0));
    c.append(inp, el('span', 'gen-chk-mark'));
    return c;
  };

  // Кноб частоты (синус).
  const freqKnob = (idx, def) => {
    const k = makeKnob({
      min: 20, max: 20000, value: val(idx, def), label: "Hz", log: true, size: KNOB_SIZE,
      onChange: (v) => setP(idx, v)
    });
    return k;
  };

  // Ряд источника.
  const row = (title, { onIdx, levelIdx, freqIdx, freqDef } = {}) => {
    const r = el('div', 'gen-row');
    r.append(el('div', 'gen-name', title));
    r.append(checkbox(onIdx, 0));
    if (freqIdx != null) r.append(freqKnob(freqIdx, freqDef ?? 1000));
    r.append(levelKnob(levelIdx, 0.2));
    return r;
  };

  body.append(
    row('Белый шум',  { onIdx: 0, levelIdx: 1 }),
    row('Розовый шум', { onIdx: 2, levelIdx: 3 }),
    row('Синус 1', { onIdx: 5, levelIdx: 6, freqIdx: 4, freqDef: 1000 }),
    row('Синус 2', { onIdx: 8, levelIdx: 9, freqIdx: 7, freqDef: 1000 }),
    row('Синус 3', { onIdx: 11, levelIdx: 12, freqIdx: 10, freqDef: 1000 }),
    row('Синус 4', { onIdx: 14, levelIdx: 15, freqIdx: 13, freqDef: 1000 })
  );
  card.appendChild(body);
  return card;
}

/* ---------- Пустой слот: выбор плагина + Пропустить ---------- */
function emptySlotCard(slotIndex, onPick, onSkip) {
  const card = el('div', 'slot-card empty');
  const head = el('div', 'slot-head');
  head.append(el('span', 'slot-name', `Слот ${slotIndex + 1}`),
              el('span', 'slot-tag', 'пусто'));
  card.appendChild(head);

  const box = el('div', 'slot-empty-box');
  box.appendChild(el('div', 'slot-empty-title', 'Плагин не выбран'));
  box.appendChild(el('div', 'slot-empty-hint',
    'Выберите плагин или пропустите слот — он останется пустым.'));

  const row = el('div', 'slot-empty-actions');
  const pick = el('button', 'btn slot-pick', 'Выбрать плагин…');
  const skip = el('button', 'slot-skip', 'Пропустить');
  pick.addEventListener('click', onPick);
  skip.addEventListener('click', onSkip);
  row.append(pick, skip);
  box.appendChild(row);
  card.appendChild(box);
  return card;
}

/* ---------- Сайдчейн нативного детектора (gate/comp/eq8-динамика) ---------- */
// Источники — в том же домене, что и приёмник: каналы для strip, шины для bus.
// API: POST /api/slot/sidechain {kind, ch, slot, enabled, source, key_*}.
function sidechainPane({ slot, kind, itemId, slotIdx, sources, onSc }) {
  const sc = slot?.sc || {};
  const onlyStripBus = kind === 'strip' || kind === 'bus';
  if (!onlyStripBus) return null;              // AUX/FX/мастер сайдчейна не имеют

  const card = el('div', 'slot-card sidechain');
  const head = el('div', 'slot-head');
  head.append(el('span', 'slot-name', 'Сайдчейн'),
              el('span', 'slot-tag', kind === 'strip' ? 'канал' : 'шина'));
  card.appendChild(head);

  const body = el('div', 'clap-params');

  // — Вкл/выкл + источник
  const enableChk = el('input'); enableChk.type = 'checkbox';
  enableChk.checked = !!sc.enabled;
  const srcSel = el('select', 'cfg-select');
  const selfId = itemId;
  sources.forEach(s => {
    // Самоссылка запрещена (для strip). Для шин движок тоже её не любит.
    if (s.id === selfId) return;
    const o = el('option', null, s.name || (kind === 'strip' ? `CH ${s.id + 1}` : `BUS ${s.id + 1}`));
    o.value = String(s.id);
    if (s.id === sc.source) o.selected = true;
    srcSel.appendChild(o);
  });
  srcSel.disabled = !sc.enabled;

  const fire = () => {
    onSc?.({
      kind, ch: itemId, slot: slotIdx,
      enabled: enableChk.checked,
      source: enableChk.checked ? Number(srcSel.value) : -1,
      key_mode: Number(keyModeSel.value), key_freq: Number(keyFreq.value), key_q: Number(keyQ.value)
    });
  };
  enableChk.addEventListener('change', () => {
    srcSel.disabled = !enableChk.checked;
    if (enableChk.checked && !srcSel.value && srcSel.options.length) srcSel.selectedIndex = 0;
    fire();
  });
  srcSel.addEventListener('change', fire);

  const row1 = el('label', 'cfg-field');
  row1.append(el('span', 'cfg-label', 'Включён'), enableChk);
  const row2 = el('label', 'cfg-field');
  row2.append(el('span', 'cfg-label', 'Источник'), srcSel);
  body.append(row1, row2);

  // — Детектор ключа (если ядро его использует)
  const keyModeSel = el('select', 'cfg-select');
  [['Широкополосный', 0], ['High-pass', 1], ['Low-pass', 2], ['Band-pass', 3]]
    .forEach(([n, v]) => { const o = el('option', null, n); o.value = String(v); if (v === (sc.key_mode ?? 0)) o.selected = true; keyModeSel.appendChild(o); });
  const keyFreq = el('input', 'cfg-input'); keyFreq.type = 'number';
  keyFreq.min = '20'; keyFreq.max = '20000'; keyFreq.step = '10';
  keyFreq.value = sc.key_freq ?? 1000; keyFreq.disabled = !sc.enabled || (sc.key_mode ?? 0) === 0;
  const keyQ = el('input', 'cfg-input'); keyQ.type = 'number';
  keyQ.min = '0.1'; keyQ.max = '10'; keyQ.step = '0.1'; keyQ.value = sc.key_q ?? 0.7;
  keyQ.disabled = !sc.enabled || (sc.key_mode ?? 0) === 0;
  keyModeSel.disabled = !sc.enabled;
  keyModeSel.addEventListener('change', () => {
    const on = (Number(keyModeSel.value) !== 0) && sc.enabled;
    keyFreq.disabled = !on; keyQ.disabled = !on;
    fire();
  });
  keyFreq.addEventListener('change', fire);
  keyQ.addEventListener('change', fire);

  const row3 = el('label', 'cfg-field');
  row3.append(el('span', 'cfg-label', 'Детектор'), keyModeSel);
  const row4 = el('label', 'cfg-field');
  row4.append(el('span', 'cfg-label', 'Частота, Гц'), keyFreq);
  const row5 = el('label', 'cfg-field');
  row5.append(el('span', 'cfg-label', 'Q'), keyQ);
  body.append(row3, row4, row5);

  card.appendChild(body);
  return card;
}

/* ---------- CFG: конфигурация канала ---------- */
function cfgPane(item, kind, { onUpdate, busItems, onDelete } = {}) {
  const wrap = el('div', 'cfg');
  const grid = el('div', 'cfg-grid');

  const field = (label, node) => {
    const f = el('label', 'cfg-field');
    f.append(el('span', 'cfg-label', label), node);
    grid.appendChild(f);
    return node;
  };

  const name = el('input', 'cfg-input'); name.value = item.name || '';
  // Имя фиксируется по blur/Enter, а не на каждый символ: иначе пересборка
  // плана (и подмена DOM) дёргается на каждой букве.
  const commitName = () => {
    const v = name.value.trim();
    if (v && v !== item.name) onUpdate?.({ name: v });
  };
  name.addEventListener('blur', commitName);
  name.addEventListener('keydown', e => { if (e.key === 'Enter') name.blur(); });
  field('Имя', name);

  // Цвет — только метаданные UI (в модели цвета нет: это свойство раскладки).
  const colors = el('div', 'cfg-colors');
  ['--a1','--a2','--a3','--a4','--a5','--a6','--a7','--a8'].forEach(c => {
    const sw = el('button', 'cfg-sw');
    sw.style.background = `var(${c})`;
    sw.addEventListener('click', () => {
      colors.querySelectorAll('.cfg-sw').forEach(x => x.classList.remove('on'));
      sw.classList.add('on');
      onUpdate?.({ color: c });
    });
    if (c === item.color) sw.classList.add('on');
    colors.appendChild(sw);
  });
  field('Цвет', colors);

  // Вход — физический канал устройства (у шин/AUX/FX входа нет).
  if (kind === 'strip') {
    const inp = el('select', 'cfg-select');
    inp.append(el('option', null, 'None'));
    const cur = item.input ?? -1;
    const count = Math.max(8, (cur ?? 0) + 1);
    for (let i = 0; i < count; ++i) {
      const o = el('option', null, `In ${i + 1}`);
      o.value = String(i);
      if (i === cur) o.selected = true;
      inp.appendChild(o);
    }
    if (cur < 0) inp.firstChild.selected = true;
    inp.addEventListener('change', () => {
      const v = inp.value === 'None' ? -1 : Number(inp.value);
      onUpdate?.({ input: v });
    });
    field('Вход', inp);

    // Выход (main) — мастер или одна из сабгрупп.
    const out = el('select', 'cfg-select');
    const groups = busItems || [];
    out.append(el('option', null, 'Master'));
    groups.forEach((b, i) => {
      const o = el('option', null, b.name);
      o.value = String(i);
      out.appendChild(o);
    });
    out.selectedIndex = (item.group ?? -1) >= 0 ? (item.group + 1) : 0;
    out.addEventListener('change', () => {
      onUpdate?.({ group: out.selectedIndex === 0 ? -1 : out.selectedIndex - 1 });
    });
    field('Выход', out);

    // Ассинг в сабгруппы: у канала ОДНА группа назначения main.
    const assign = el('div', 'cfg-assign');
    if (!groups.length) {
      assign.appendChild(el('span', 'cfg-label', 'Сабгрупп ещё нет'));
    }
    groups.forEach((b, i) => {
      const row = el('label', 'cfg-chk');
      const cb = el('span', 'chk' + (item.group === i ? ' on' : ''));
      cb.append(el('span', 'chk-box'), document.createTextNode(b.name));
      cb.addEventListener('click', () => {
        // Повторный клик снимает назначение (main → мастер).
        const next = item.group === i ? -1 : i;
        onUpdate?.({ group: next });
      });
      row.appendChild(cb);
      assign.appendChild(row);
    });
    field('Ассинг в сабгруппы', assign);

    const phase = el('label', 'cfg-chk');
    const ph = el('span', 'chk' + (item.phase ? ' on' : ''));
    ph.append(el('span', 'chk-box'), document.createTextNode('Инверсия фазы'));
    ph.addEventListener('click', () => {
      const on = !ph.classList.contains('on');
      ph.classList.toggle('on', on);
      onUpdate?.({ phase: on });
    });
    phase.appendChild(ph);
    field('Фаза', phase);
  }

  // Моно/стерео — у канала и AUX (шины и мастер всегда стерео).
  // Канал: стерео = вход + соседний физический (input, input+1).
  // AUX: стерео = панорама ПОСЫЛА раскладывает L/R.
  if (kind === 'strip' || kind === 'aux') {
    const mode = el('label', 'cfg-chk');
    const cb = el('span', 'chk' + (item.stereo ? ' on' : ''));
    cb.append(el('span', 'chk-box'), document.createTextNode('Стерео'));
    cb.addEventListener('click', () => {
      const on = !cb.classList.contains('on');
      cb.classList.toggle('on', on);
      item.stereo = on;
      onUpdate?.({ stereo: on });
    });
    mode.appendChild(cb);
    field(kind === 'strip' ? 'Вход' : 'Режим', mode);
  }

  // AUX/FX: слышимость в мастер — реальный флаг движка.
  if (kind === 'aux' || kind === 'fx') {
    const toMaster = el('label', 'cfg-chk');
    const cb = el('span', 'chk' + (item.toMaster ? ' on' : ''));
    cb.append(el('span', 'chk-box'), document.createTextNode('Слышен в мастере'));
    cb.addEventListener('click', () => {
      const on = !cb.classList.contains('on');
      cb.classList.toggle('on', on);
      onUpdate?.({ to_master: on });
    });
    toMaster.appendChild(cb);
    field(kind === 'aux' ? 'Монитор' : 'Возврат', toMaster);
  }

  // Trim — только у каналов/шин/AUX/FX (у мастера его нет).
  if (kind !== 'master') {
    const trim = el('input', 'cfg-input');
    trim.type = 'number'; trim.value = item.trim ?? 0; trim.step = 0.5;
    trim.addEventListener('change', () => onUpdate?.({ trim: Number(trim.value) }));
    field('Trim, дБ', trim);
  }

  // Мьют-группа (каналы и шины): mute любого участника глушит всю группу.
  if (kind === 'strip' || kind === 'bus') {
    const mg = el('select', 'cfg-select');
    const none = el('option', null, '— нет —'); none.value = '-1';
    mg.appendChild(none);
    for (let g = 0; g < 8; ++g) {
      const o = el('option', null, `Группа ${g + 1}`);
      o.value = String(g);
      mg.appendChild(o);
    }
    mg.value = String(item.muteGroup ?? -1);
    mg.addEventListener('change', () => onUpdate?.({ mute_group: Number(mg.value) }));
    field('Мьют-группа', mg);
  }

  // Удаление — destructive, поэтому с подтверждением вторым нажатием.
  // Шины/AUX/FX удаляются только последними (см. EntityOps в движке).
  if (onDelete) {
    const label = kind === 'strip' ? 'Удалить канал'
                : kind === 'bus'   ? 'Удалить сабгруппу'
                : kind === 'aux'   ? 'Удалить AUX-шину'
                : kind === 'fx'    ? 'Удалить FX-канал'
                : 'Удалить';
    const del = el('button', 'cfg-danger', label);
    let armed = false;
    del.addEventListener('click', () => {
      if (!armed) {
        armed = true;
        del.textContent = 'Нажмите ещё раз — канал будет удалён';
        setTimeout(() => {
          if (!del.isConnected) return;
          armed = false;
          del.textContent = label;
        }, 4000);
        return;
      }
      onDelete(item);
    });
    const f = el('div', 'cfg-field');
    f.appendChild(del);
    grid.appendChild(f);
  }

  wrap.appendChild(grid);
  return wrap;
}

/* ---------- Окно EDIT ---------- */
export function renderEditScreen({
  screen, session, activeIndex, onSelectIndex, onSlotPick, onSlotSkip, onTabChange,
  onSlotReplace, onSlotClear, onSlotToggleBypass, onSlotParam, onCfgChange,
  cfgKindOf, cfgBusItems, clapParamLoader, onEntityDelete,
  onSlotMoveLeft, onSlotMoveRight, meterOf, onEditParam,
  templateScreen, onAddChannel, slotsEnabled = true,
  scSources, onSidechain
}) {
  const root = el('div', 'edit-screen');

  // Активный объект и его зона
  const kind = session.kind || 'channels';
  const items = session.items || [];
  const item = items[activeIndex] || items[0] || { name: '—' };
  // Тип сущности для CFG: канал/сабгруппа/AUX/FX определяет набор полей.
  const itemKind = cfgKindOf ? cfgKindOf(item) : 'strip';

  // ---- каркас: [левый стрип] [центр: вкладки+панель+селектор] [мастер] ----
  const leftCol = el('div', 'edit-col-left');
  const center  = el('div', 'edit-col-center');
  const rightCol = el('div', 'edit-col-right');
  // Хелпер сборки живого ctx для стрипа (канал слева / мастер справа).
  const makeCtx = (it, zk) => ({
    scope: 'template',
    zone: zk,
    color: it.color,
    title: () => it.name,
    titleColor: () => it.color,
    value: (p) => p === 'pan' ? (it.pan ?? 0) : it.value,
    set: (p, v) => {
      if (p === 'pan') it.pan = v;
      else if (p === 'faderDb') it.value = v;
      onEditParam?.(it, p, v);
    },
    state: (p) => zk === 'master'
      ? (p === 'mute' ? !!it.emergency : p === 'limiter' ? (it.limiter ?? 0) > 0 : false)
      : !!it[p],
    toggle: (p, on) => {
      if (zk === 'master') {
        if (p === 'limiter') { it.limiter = on ? -1 : 0; onEditParam?.(it, 'limiter', it.limiter); return; }
        it.emergency = on; onEditParam?.(it, 'emergency', on ? 1 : 0); return;
      }
      it[p] = on;
      onEditParam?.(it, p, on ? 1 : 0);
    },
    level:   () => meterOf?.(it, 'mono') ?? 0,
    levelL:  () => meterOf?.(it, 'L') ?? 0,
    levelR:  () => meterOf?.(it, 'R') ?? 0
  });

  // ---- вкладки ----
  const tabs = el('div', 'edit-tabs');
  // У мастера нет слотов (в модели их нет) — только CFG.
  const nSlots = slotsEnabled ? (screen.editSlots ?? 8) : 0;
  const tabNames = ['CFG', ...Array.from({ length: nSlots }, (_, i) => `СЛОТ ${i + 1}`)];
  const activeTab = screen.editActiveTab ?? 0;
  tabNames.forEach((name, i) => {
    const t = el('button', 'edit-tab' + (i === activeTab ? ' active' : ''), name);
    t.dataset.tab = i;
    t.addEventListener('click', () => {
      screen.editActiveTab = i;
      if (onTabChange) onTabChange(i);
    });
    if (i > 0) {
      // Долгий тап по вкладке слота — меню слота.
      let timer = null;
      t.addEventListener('pointerdown', () => {
        timer = setTimeout(() => showSlotMenu(t, i - 1, onSlotReplace, onSlotClear,
          onSlotToggleBypass, onSlotMoveLeft, onSlotMoveRight, nSlots), 600);
      });
      ['pointerup', 'pointerleave', 'pointercancel'].forEach(ev =>
        t.addEventListener(ev, () => clearTimeout(timer)));
    }
    tabs.appendChild(t);
  });

  // ---- ЛЕВЫЙ стрип: выбранный объект (как в MIX) ----
  const tpl = templateFor(templateScreen || screen, kind);
  const leftStrip = el('div', 'edit-strip');
  leftStrip.appendChild(renderStrip(screen, tpl,
    makeCtx(item, itemKind === 'strip' ? 'channels' : kind === 'subgroup' ? 'subgroup' : kind)));
  leftCol.appendChild(leftStrip);

  // ---- ПРАВЫЙ стрип: мастер ----
  // Если слева УЖЕ выбран мастер — не дублируем его в правой колонке.
  const masterItem = session.master;
  if (masterItem && item !== masterItem) {
    const mtpl = templateFor(templateScreen || screen, 'master');
    const rightStrip = el('div', 'edit-strip');
    rightStrip.appendChild(renderStrip(screen, mtpl, makeCtx(masterItem, 'master')));
    rightCol.appendChild(rightStrip);
  }

  // содержимое выбранной вкладки
  const pane = el('div', 'edit-pane');
  if (activeTab === 0) {
    pane.appendChild(cfgPane(item, itemKind, {
      busItems: cfgBusItems,
      onUpdate: patch => onCfgChange?.(item, patch),
      onDelete: onEntityDelete
    }));
  } else {
    const slotIdx = activeTab - 1;
    const slot = (item.slots || [])[slotIdx];
    if (!slot) {
      pane.appendChild(emptySlotCard(slotIdx,
        () => onSlotPick && onSlotPick(slotIdx),
        () => onSlotSkip && onSlotSkip(slotIdx)));
    } else if (slot.type.startsWith('clap:')) {
      // AmpForge (реальный CLAP-плагин): свой pedalboard-UI вместо списка.
      if (slot.type.includes('com.ampforge.headless') && clapParamLoader) {
        const holder = el('div', 'native-wrap');
        holder.appendChild(el('div', 'clap-loading', 'Загрузка параметров…'));
        pane.appendChild(holder);
        const kindCode = itemKind;
        const setParam = (idx, v) => onSlotParam?.(item, slotIdx, idx, v);
        Promise.resolve(clapParamLoader(item, slotIdx, kindCode)).then((list) => {
          if (!holder.isConnected) return;
          holder.innerHTML = '';
          const card = renderAmpForge({ params: list || [], setParam,
            onBypass: onSlotToggleBypass ? on => onSlotToggleBypass(slotIdx, on) : null,
            bypass: !!slot.bypass, kind: kindCode, ch: item.id, slotIdx, host: holder });
          holder.appendChild(card);
        }).catch(() => { holder.innerHTML = ''; });
      } else {
        pane.appendChild(clapPluginCard(item, slotIdx, itemKind, {
          onParam: onSlotParam ? (i, v) => onSlotParam(item, slotIdx, i, v) : null,
          onBypass: onSlotToggleBypass ? on => onSlotToggleBypass(slotIdx, on) : null,
          bypass: !!slot.bypass,
          fetchParams: clapParamLoader
        }));
      }
    } else {
      // Нативные ядра: EQ8 и Gate — полноценные UI (как в livemixer),
      // на УНИВЕРСАЛЬНОМ протоколе: params через /api/slot/params, метры
      // через /api/slot/meters. Остальные — простой список кнобов.
      const simpleNative = () => nativePluginCard(slot.type, {
        slot,
        onParam: onSlotParam ? (paramIdx, v) => onSlotParam(item, slotIdx, paramIdx, v) : null,
        onBypass: onSlotToggleBypass ? on => onSlotToggleBypass(slotIdx, on) : null
      });

      if (slot.type === 'gen') {
        // Генератор сигналов: свой UI (чекбоксы/Sliders/кнобы частоты).
        pane.appendChild(renderGenerator(slot, {
          onParam: onSlotParam ? (idx, v) => onSlotParam(item, slotIdx, idx, v) : null,
          onBypass: onSlotToggleBypass ? on => onSlotToggleBypass(slotIdx, on) : null
        }));
      } else if (slot.type.startsWith('lsp') || slot.type.startsWith('calf')) {
        // LSP/Calf-ядра (Gate/Comp/Limiter/EQ/Chorus/Phaser/…): общий экран с
        // ручками по реальным параметрам, графиком и (у LSP) GR-метром.
        const holder = el('div', 'native-wrap');
        holder.appendChild(el('div', 'clap-loading', 'Загрузка параметров…'));
        pane.appendChild(holder);
        const kindCode = itemKind;
        const setParam = (idx, v) => onSlotParam?.(item, slotIdx, idx, v);
        Promise.resolve(clapParamLoader ? clapParamLoader(item, slotIdx, kindCode) : [])
          .then((list) => {
            if (!holder.isConnected) return;
            holder.innerHTML = '';
            const params = (list || []).map(p => ({ ...p, value: p.value ?? p.def }));
            const labels = { lspgate: 'LSP Gate', lspcomp: 'LSP Compressor', lsplimiter: 'LSP Limiter', lspeq16: 'LSP Parametric EQ', lspgeq32: 'LSP Graphic EQ', lspmbcomp: 'LSP Multiband Comp', lspdeesser: 'LSP De-esser', calfchorus: 'Calf Chorus', calfphaser: 'Calf Phaser' };
            const render = slot.type === 'lspeq16' ? renderLspEq
                         : slot.type === 'lspgeq32' ? renderLspGraphicEq
                         : slot.type === 'lspmbcomp' ? renderLspMb
                         : slot.type.startsWith('calf') ? renderCalf
                         : renderLsp;
            holder.appendChild(render({ params, setParam,
              onBypass: onSlotToggleBypass ? on => onSlotToggleBypass(slotIdx, on) : null,
              bypass: !!slot.bypass, kind: kindCode, ch: item.id, slotIdx, host: holder,
              label: labels[slot.type] || 'LSP', type: slot.type }));
            // Сайдчейн-источник для детекторных LSP-ядер (комп, MB-комп).
            if (scSources && onSidechain && (slot.type === 'lspcomp' || slot.type === 'lspmbcomp')) {
              const scp = sidechainPane({ slot, kind: kindCode, itemId: item.id, slotIdx, sources: scSources, onSc: onSidechain });
              if (scp) holder.appendChild(scp);
            }
          })
          .catch(() => { holder.innerHTML = ''; holder.appendChild(simpleNative()); });
      } else if (slot.type === 'dfhall' || slot.type === 'dfroom' || slot.type === 'dfearly' || slot.type === 'dfplate') {
        const holder = el('div', 'native-wrap');
        holder.appendChild(el('div', 'clap-loading', 'Загрузка параметров…'));
        pane.appendChild(holder);
        const setParam = (idx, v) => onSlotParam?.(item, slotIdx, idx, v);
        const dfLabels = { dfhall: 'Dragonfly Hall Reverb', dfroom: 'Dragonfly Room Reverb',
                           dfearly: 'Dragonfly Early Reflections', dfplate: 'Dragonfly Plate Reverb' };
        const bypassArg = onSlotToggleBypass ? on => onSlotToggleBypass(slotIdx, on) : null;
        Promise.resolve(clapParamLoader ? clapParamLoader(item, slotIdx, itemKind) : [])
          .then((list) => {
            if (!holder.isConnected) return;
            holder.innerHTML = '';
            const params = (list || []).map(p => ({ ...p, value: p.value ?? p.def }));
            const common = { params, setParam, onBypass: bypassArg, bypass: !!slot.bypass,
                             kind: itemKind, ch: item.id, slotIdx, host: holder, label: dfLabels[slot.type] };
            holder.appendChild(slot.type === 'dfhall' ? renderDragonfly(common) : renderDragonflyGeneric(common));
          })
          .catch(() => { holder.innerHTML = ''; holder.appendChild(simpleNative()); });
      } else if (slot.type === 'eq8' || slot.type === 'gate' || slot.type === 'ampforge') {
        const holder = el('div', 'native-wrap');
        holder.appendChild(el('div', 'clap-loading', 'Загрузка параметров…'));
        pane.appendChild(holder);
        const kindCode = itemKind;               // strip|bus|aux|fx
        const setParam = (idx, v) => onSlotParam?.(item, slotIdx, idx, v);
        Promise.resolve(clapParamLoader ? clapParamLoader(item, slotIdx, kindCode) : [])
          .then((list) => {
            if (!holder.isConnected) return;
            holder.innerHTML = '';
            const params = (list || []).map(p => ({ ...p, value: p.value ?? p.def }));
            const bypassArg = onSlotToggleBypass ? on => onSlotToggleBypass(slotIdx, on) : null;
            let card;
            if (slot.type === 'eq8') {
              card = renderEq8({ params, setParam, onBypass: bypassArg,
                  bypass: !!slot.bypass, kind: kindCode, ch: item.id, slotIdx, host: holder,
                  sc: slot.sc, scSources, onSidechain });
            } else if (slot.type === 'ampforge') {
              card = renderAmpForge({ params, setParam, onBypass: bypassArg,
                  bypass: !!slot.bypass, kind: kindCode, ch: item.id, slotIdx, host: holder });
            } else {
              card = renderGate({ params, setParam, onBypass: bypassArg,
                  bypass: !!slot.bypass, kind: kindCode, ch: item.id, slotIdx, host: holder });
            }
            holder.appendChild(card);
            // Сайдчейн — для детекторных ядер (gate/comp/MB-комп). У eq8
            // сайдчейн встроен в панель динамической полосы (см. native-eq8.js).
            if (scSources && onSidechain && (slot.type === 'gate' || slot.type === 'comp' || slot.type === 'lspcomp' || slot.type === 'lspmbcomp')) {
              const scp = sidechainPane({ slot, kind: kindCode, itemId: item.id, slotIdx, sources: scSources, onSc: onSidechain });
              if (scp) holder.appendChild(scp);
            }
          })
          .catch(() => { holder.innerHTML = ''; holder.appendChild(simpleNative()); });
      } else {
        pane.appendChild(simpleNative());
      }
    }
  }
  // Сборка центральной колонки: вкладки сверху, панель, селектор снизу.
  center.append(tabs, pane);

  // ---- лента выбора каналов/шин/AUX/FX (скроллится) ----
  const strip = el('div', 'edit-ribbon');
  items.forEach((it, i) => {
    const mini = el('div', 'edit-mini' + (i === activeIndex ? ' on' : ''));
    mini.style.setProperty('--fc', `var(${it.color})`);
    mini.append(
      el('div', 'edit-mini-name', it.name),
      el('div', 'edit-mini-meter')
    );
    mini.addEventListener('click', () => onSelectIndex && onSelectIndex(i));
    strip.appendChild(mini);
  });
  // «+ Канал» — создание канала живёт в EDIT (из MIX «+» убраны).
  if (onAddChannel) {
    const add = el('button', 'edit-mini-add', '+ Канал');
    add.addEventListener('click', onAddChannel);
    strip.appendChild(add);
  }
  center.appendChild(strip);

  // ---- плашка-подсказка параметра (внизу справа над лентой) ----
  // Кноб при наведении/перетаскивании шлёт глобальное событие 'mixg-hint';
  // здесь показываем описание параметра (что регулирует). Живёт в центре
  // (position:absolute), чтобы не сдвигать раскладку.
  const hint = el('div', 'edit-hint');
  hint.setAttribute('aria-live', 'polite');
  center.appendChild(hint);
  const onHint = (e) => {
    const text = e?.detail?.text || '';
    if (text) { hint.textContent = text; hint.classList.add('on'); }
    else { hint.classList.remove('on'); }
  };
  document.addEventListener('mixg-hint', onHint);
  // Снимаем слушатель, когда экран перемонтируется (карточка отвязана).
  const origRemove = root.remove.bind(root);
  root.remove = () => { document.removeEventListener('mixg-hint', onHint); origRemove(); };

  root.append(leftCol, center, rightCol);
  return root;
}

/* ---------- Долгий тап по вкладке слота: меню слота ---------- */
// Пункты без обработчика показываются приглушёнными, а не молча ничего не делают.
function showSlotMenu(anchor, slotIdx, onReplace, onClear, onBypass, onMoveLeft, onMoveRight, slotCount) {
  const items = [
    ['Заменить плагин', onReplace ? () => onReplace(slotIdx) : null],
    ['Очистить слот',   onClear   ? () => onClear(slotIdx)   : null],
    // Порядок обработки важен: гейт до компрессора и наоборот дают разный звук.
    ['Переместить ◀ влево', (onMoveLeft && slotIdx > 0) ? () => onMoveLeft(slotIdx) : null],
    ['Переместить ▶ вправо',
      (onMoveRight && slotCount != null && slotIdx < slotCount - 1)
        ? () => onMoveRight(slotIdx) : null],
    ['Bypass',           onBypass  ? () => onBypass(slotIdx)  : null]
  ];
  const menu = el('div', 'slot-menu');
  items.forEach(([lbl, fn]) => {
    const it = el('button', 'slot-menu-item' + (fn ? '' : ' off'), lbl);
    it.addEventListener('click', () => {
      menu.remove();
      if (fn) fn();
    });
    menu.appendChild(it);
  });
  const r = anchor.getBoundingClientRect();
  menu.style.cssText = `position:fixed;left:${r.left}px;top:${r.bottom + 4}px;z-index:200`;
  document.body.appendChild(menu);
  setTimeout(() => document.addEventListener('pointerdown', function off(e) {
    if (!menu.contains(e.target)) { menu.remove(); document.removeEventListener('pointerdown', off); }
  }), 0);
}
