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

import { renderStrip } from './renderer.js';
import { templateFor } from './layout-model.js';
import { renderEq8 } from './native-eq8.js';
import { renderGate } from './native-gate.js';
import { renderComp } from './native-comp.js';
import { renderRcomp } from './native-rcomp.js';
import { renderCabIr } from './native-cab.js';
import { renderAmpForge } from './native-ampforge.js';
import { renderAmpSim } from './native-ampsim.js';
import { renderSvt } from './native-svt.js';
import { renderLsp } from './native-lsp.js';

import { renderLspEq } from './native-lspeq.js';
import { renderLspGraphicEq } from './native-lspgeq.js';
import { renderLspMb } from './native-lspmb.js';
import { renderCalf } from './native-calf.js';
import { renderDragonfly, renderDragonflyGeneric } from './native-dragonfly.js';
import { makeKnob, KNOB_SIZE } from './native-controls.js';
import { makeMixCtx } from './strip-descriptor.js';
import { makePresetBar } from './presets.js';

const el = (tag, cls, html) => {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  if (html != null) e.innerHTML = html;
  return e;
};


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
  rcomp: { label: 'R_COMPRESSOR', knobs: [
    ['THR', -60, 24, 0], ['RATIO', 1, 100, 4], ['ATTACK', 0.1, 500, 3, true],
    ['RELEASE', 1, 5000, 300, true], ['KNEE', 0, 24, 0], ['MAKEUP', 0, 24, 0]
  ]},
  delay:{ label: 'Delay',     knobs: [['TIME', 0, 2000, 250, true]], sync: 1, div: 2 },
  // Delay FX: time, feedback, mix, mode(0..3: stereo/ping-pong/LR/RL), damp, width.
  delayfx:{ label: 'Delay FX', knobs: [
    ['TIME', 1, 2000, 300, true], ['FEEDBK', 0, 0.95, 0.3], ['MIX', 0, 1, 0.3],
    ['MODE', 0, 3, 0], ['DAMP', 0, 1, 0], ['WIDTH', 0, 1, 1]
  ], sync: 6, div: 7 },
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

  // stepper и slider — единый кноп (makeKnob), как во всех панелях.
  // label не дублируем — имя уже в .clap-name строки.
  const knob = makeKnob({
    min: p.min, max: p.max, value: p.value, log: false, size: KNOB_SIZE,
    label: '', unit: '', hint: p.name || '',
    onChange: (v) => onParam?.(v),
  });
  val.textContent = fmtParam(p.value);
  return { el: knob, val };
}

/* ---------- Карточка CLAP-плагина ----------
   Внешний плагин не отдаёт макет: строим универсальный список параметров
   из /api/slot/params (имя/диапазон/текущее значение). UI-конструктор (решение C)
   позже заменит этот список своей раскладкой на те же параметры. */
function clapPluginCard(item, slotIdx, kind, { onParam, onBypass, bypass, fetchParams }) {
  const card = el('div', 'slot-card clap' + (bypass ? ' bypassed' : ''));
  const head = el('div', 'slot-head');
  const title = el('span', 'slot-name', 'CLAP');
  const tag = el('span', 'slot-tag', 'external');
  const bypassBtn = el('button', 'slot-bypass' + (bypass ? ' on' : ''), 'BYPASS');
  if (onBypass) bypassBtn.addEventListener('click', () => onBypass(!bypass));
  else bypassBtn.disabled = true;
  head.append(title, tag, bypassBtn);

  const body = el('div', 'clap-params');
  body.appendChild(el('div', 'clap-loading', 'Loading parameters…'));
  card.append(head, body);

  if (!fetchParams) return card;

  fetchParams(item, slotIdx, kind).then(params => {
    if (!card.isConnected) return;
    title.textContent = item.name ? `${item.name}` : 'CLAP';
    body.innerHTML = '';
    if (!params.length) {
      body.appendChild(el('div', 'clap-loading',
        'Parameters unavailable: plugin is not loaded or missing from disk.'));
      return;
    }

    const search = el('input', 'clap-search');
    search.placeholder = `Filter by name… (${params.length})`;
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
        name.title = `id ${p.id} · ${p.min}…${p.max} · type ${clapControlType(p)}`;

        const ctrl = buildClapControl(p, v => onParam?.(p.index, v));
        row.append(name, ctrl.el, ctrl.val);
        list.appendChild(row);
        rows.push({ p, row });
      }
      if (!list.children.length) list.appendChild(el('div', 'clap-loading', 'Nothing found'));
    };

    search.addEventListener('input', () => renderRows(search.value));
    renderRows();
  }).catch(err => {
    if (!card.isConnected) return;
    body.innerHTML = '';
    body.appendChild(el('div', 'clap-loading', 'Error: ' + (err?.message || err)));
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
    bypassBtn.title = 'Enable/disable processing (knobs unchanged)';
    bypassBtn.addEventListener('click', () => onBypass(!slot?.bypass));
  } else {
    bypassBtn.disabled = true;
  }
  head.append(
    el('span', 'slot-name', ui?.label || type),
    el('span', 'slot-tag', 'native'),
    bypassBtn
  );
  card.appendChild(head);

  const values = slot?.values || [];
  const grid = el('div', 'knob-grid');
  const syncOnNow = ui?.sync != null && (values[ui.sync] > 0.5);
  (ui?.knobs || []).forEach(([name, min, max, def, log, pin], i) => {
    // pin — явный индекс параметра в дескрипторе (если ручки не совпадают
    // с порядком параметров, напр. AmpForge). Иначе — позиция в гриде.
    const paramIdx = (pin !== undefined && pin !== null) ? pin : i;
    // Реальное значение из модели, иначе — дефолт макета.
    const cur = values[paramIdx] !== undefined ? values[paramIdx] : def;

    // TIME при SYNC: кноб read-only, показывает эффективное время от BPM × делителя.
    if (syncOnNow && paramIdx === 0 && ui.div != null) {
      const DIVF = [1, 0.5, 0.25, 0.125, 0.0625];
      const divIdx = Math.round(values[ui.div] ?? 2);
      let bpm = 120;
      const eff = () => Math.round(60000 / bpm * (DIVF[divIdx] ?? 0.25) * 10) / 10;
      const knob = makeKnob({ min, max, value: eff(), log: !!log, label: name + ' (SYNC)',
        size: KNOB_SIZE, onChange: null, format: (x) => `${x.toFixed(1)} ms` });
      fetch('/api/tempo').then(r => r.json()).then(j => { if (j && j.bpm) { bpm = j.bpm; knob.setValue(eff()); } }).catch(() => {});
      // Живое обновление при смене темпа (tap) — опрос, пока карточка в DOM.
      const timer = setInterval(() => {
        if (!knob.isConnected) { clearInterval(timer); return; }
        fetch('/api/tempo').then(r => r.json()).then(j => { if (j && j.bpm) { bpm = j.bpm; knob.setValue(eff()); } }).catch(() => {});
      }, 400);
      grid.appendChild(knob);
      return;
    }

    // Единый кноп (makeKnob) — тот же вид и поведение, что во всех панелях.
    const knob = makeKnob({
      min, max, value: cur, log: !!log, label: name, size: KNOB_SIZE,
      onChange: onParam ? (v) => onParam(paramIdx, v) : null,
    });
    grid.appendChild(knob);
  });
  card.appendChild(grid);

  // Синхронизация с глобальным темпом (tap-tempo): кнопка SYNC + делитель.
  if (ui?.sync != null && ui?.div != null) {
    const syncIdx = ui.sync, divIdx = ui.div;
    const syncOn = values[syncIdx] > 0.5;
    const row = el('div', 'clap-field sync-row');
    const toggle = el('button', 'clap-bypass-like sync-toggle' + (syncOn ? ' on' : ''),
      syncOn ? 'SYNC: ON' : 'SYNC: OFF');
    toggle.addEventListener('click', () => {
      const on = !(values[syncIdx] > 0.5);
      values[syncIdx] = on ? 1 : 0;
      if (onParam) onParam(syncIdx, on ? 1 : 0);
      toggle.textContent = on ? 'SYNC: ON' : 'SYNC: OFF';
      toggle.classList.toggle('on', on);
    });
    const DIVS = [['1', 0], ['1/2', 1], ['1/4', 2], ['1/8', 3], ['1/16', 4]];
    const sel = el('select', 'cfg-select');
    DIVS.forEach(([label, val]) => { const o = el('option', null, label); o.value = String(val); if (Math.round(values[divIdx] ?? 2) === val) o.selected = true; sel.appendChild(o); });
    sel.addEventListener('change', () => {
      const v = Number(sel.value);
      values[divIdx] = v;
      if (onParam) onParam(divIdx, v);
    });
    row.append(el('span', 'clap-name', 'Divider'), sel, toggle);
    card.appendChild(row);
  }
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
  head.append(el('span', 'slot-name', 'Generator'), el('span', 'slot-tag', 'native'), bypassBtn);
  card.appendChild(head);

  const body = el('div', 'gen-body');
  const setP = (i, v) => onParam?.(i, v);

  // Уровень — КНОБ 0..100% (в движок уходит 0..1).
  const levelKnob = (idx, def) => makeKnob({
    min: 0, max: 100, value: Math.round(val(idx, def) * 100), label: 'lvl', unit: "%", size: KNOB_SIZE,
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
    row('White noise',  { onIdx: 0, levelIdx: 1 }),
    row('Pink noise', { onIdx: 2, levelIdx: 3 }),
    row('Sine 1', { onIdx: 5, levelIdx: 6, freqIdx: 4, freqDef: 1000 }),
    row('Sine 2', { onIdx: 8, levelIdx: 9, freqIdx: 7, freqDef: 1000 }),
    row('Sine 3', { onIdx: 11, levelIdx: 12, freqIdx: 10, freqDef: 1000 }),
    row('Sine 4', { onIdx: 14, levelIdx: 15, freqIdx: 13, freqDef: 1000 })
  );
  card.appendChild(body);
  return card;
}

/* ---------- Пустой слот: выбор плагина + Пропустить ---------- */
function emptySlotCard(slotIndex, onPick, onSkip) {
  const card = el('div', 'slot-card empty');
  const head = el('div', 'slot-head');
  head.append(el('span', 'slot-name', `Slot ${slotIndex + 1}`),
              el('span', 'slot-tag', 'empty'));
  card.appendChild(head);

  const box = el('div', 'slot-empty-box');
  box.appendChild(el('div', 'slot-empty-title', 'No plugin selected'));
  box.appendChild(el('div', 'slot-empty-hint',
    'Choose a plugin or skip the slot — it will stay empty.'));

  const row = el('div', 'slot-empty-actions');
  const pick = el('button', 'btn slot-pick', 'Choose plugin…');
  const skip = el('button', 'slot-skip', 'Skip');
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
  head.append(el('span', 'slot-name', 'Sidechain'),
              el('span', 'slot-tag', kind === 'strip' ? 'channel' : 'bus'));
  card.appendChild(head);

  const body = el('div', 'clap-params');

  // — Ключ: OFF / SELF (свой сигнал) / другой источник в домене.
  //   OFF — сайдчейн выключен; SELF — детектор по своему сигналу.
  const srcSel = el('select', 'cfg-select');
  { const o = el('option', null, 'OFF'); o.value = 'off'; srcSel.appendChild(o); }
  { const o = el('option', null, 'SELF (own signal)'); o.value = 'self'; srcSel.appendChild(o); }
  const selfId = itemId;
  sources.forEach(s => {
    // Самоссылка запрещена (для strip). Для шин движок тоже её не любит.
    if (s.id === selfId) return;
    const o = el('option', null, s.name || (kind === 'strip' ? `CH ${s.id + 1}` : `BUS ${s.id + 1}`));
    o.value = String(s.id);
    srcSel.appendChild(o);
  });
  srcSel.value = !sc.enabled ? 'off' : ((sc.source ?? -1) < 0 ? 'self' : String(sc.source));
  if (!srcSel.value) srcSel.value = 'self';

  const fire = () => {
    const v = srcSel.value;
    const enabled = v !== 'off';
    onSc?.({
      kind, ch: itemId, slot: slotIdx,
      enabled,
      source: !enabled || v === 'self' ? -1 : Number(v),
      key_mode: Number(keyModeSel.value), key_freq: Number(keyFreq.value), key_q: Number(keyQ.value),
      gain_db: Number(keyGain.value || 0)
    });
  };
  srcSel.addEventListener('change', fire);

  const row2 = el('label', 'cfg-field');
  row2.append(el('span', 'cfg-label', 'Key'), srcSel);
  body.append(row2);
  const keyEnabled = !!sc.enabled;

  // — Детектор ключа (если ядро его использует)
  const keyModeSel = el('select', 'cfg-select');
  // Порядок как в ядре (Types.h): 0 off, 1 BP, 2 LP, 3 HP.
  [['Wideband', 0], ['Band-pass', 1], ['Low-pass', 2], ['High-pass', 3]]
    .forEach(([n, v]) => { const o = el('option', null, n); o.value = String(v); if (v === (sc.key_mode ?? 0)) o.selected = true; keyModeSel.appendChild(o); });
  const keyFreq = el('input', 'cfg-input'); keyFreq.type = 'number';
  keyFreq.min = '20'; keyFreq.max = '20000'; keyFreq.step = '10';
  keyFreq.value = sc.key_freq ?? 1000; keyFreq.disabled = !keyEnabled || (sc.key_mode ?? 0) === 0;
  const keyQ = el('input', 'cfg-input'); keyQ.type = 'number';
  keyQ.min = '0.1'; keyQ.max = '10'; keyQ.step = '0.1'; keyQ.value = sc.key_q ?? 0.7;
  keyQ.disabled = !keyEnabled || (sc.key_mode ?? 0) === 0;
  const keyGain = el('input', 'cfg-input'); keyGain.type = 'number';
  keyGain.min = '-60'; keyGain.max = '24'; keyGain.step = '0.5'; keyGain.value = sc.gain_db ?? 0;
  keyGain.disabled = !keyEnabled;
  keyModeSel.disabled = !keyEnabled;
  keyModeSel.addEventListener('change', () => {
    const on = (Number(keyModeSel.value) !== 0) && keyEnabled;
    keyFreq.disabled = !on; keyQ.disabled = !on;
    fire();
  });
  keyFreq.addEventListener('change', fire);
  keyQ.addEventListener('change', fire);
  keyGain.addEventListener('change', fire);

  const row3 = el('label', 'cfg-field');
  row3.append(el('span', 'cfg-label', 'Detector'), keyModeSel);
  const row4 = el('label', 'cfg-field');
  row4.append(el('span', 'cfg-label', 'Frequency, Hz'), keyFreq);
  const row5 = el('label', 'cfg-field');
  row5.append(el('span', 'cfg-label', 'Q'), keyQ);
  const row6 = el('label', 'cfg-field');
  row6.append(el('span', 'cfg-label', 'Key gain, dB'), keyGain);
  body.append(row3, row4, row5, row6);

  card.appendChild(body);
  return card;
}

/* ---------- CFG: конфигурация канала (структура — по UI-скелету) ----------
   Панели:
     1. IDENTIFICATION: NAME (крупное поле) · COLOR (чипы) · DELETE
     2. IN / OUT — 3 колонки:
          [ MONO/STEREO · INPUT SOURCE · PHASE INVERT · TRIM ]
          [ DELAY: 3 кноба — MS / METERS / FOOTS (одна величина) ]
          [ OUTPUT: вертикальный список (MASTER / SUBGROUP …), скролл внутри ]
     3. MUTE GROUP: чипы — / 1..8
   Всё в пределах окна: скролл только у списка выходов. */
function cfgPane(item, kind, { onUpdate, busItems, outs, onDelete, monoMode } = {}) {
  const wrap = el('div', 'cfg');

  const section = (title, cls) => {
    const sec = el('div', 'cfg-section' + (cls ? ' ' + cls : ''));
    if (title) sec.appendChild(el('div', 'cfg-section-title', title));
    wrap.appendChild(sec);
    return sec;
  };

  // ===================== 1. IDENTIFICATION =====================
  {
    const sec = section('Identification', 'cfg-sec-id');
    const row = el('div', 'cfg-idrow');

    const nameWrap = el('div', 'cfg-field cfg-idname');
    nameWrap.appendChild(el('span', 'cfg-label', 'Name'));
    const name = el('input', 'cfg-input cfg-name-input');
    name.value = item.name || '';
    name.spellcheck = false;
    const commitName = () => {
      const v = name.value.trim();
      if (v && v !== item.name) onUpdate?.({ name: v });
    };
    name.addEventListener('blur', commitName);
    name.addEventListener('keydown', e => { if (e.key === 'Enter') name.blur(); });
    nameWrap.appendChild(name);
    row.appendChild(nameWrap);

    const colWrap = el('div', 'cfg-field cfg-idcolor');
    colWrap.appendChild(el('span', 'cfg-label', 'Color'));
    const colors = el('div', 'cfg-colors');
    ['--a1','--a2','--a3','--a4','--a5','--a6','--a7','--a8'].forEach(c => {
      const sw = el('button', 'cfg-sw');
      sw.title = c;
      sw.style.background = `var(${c})`;
      sw.addEventListener('click', () => {
        colors.querySelectorAll('.cfg-sw').forEach(x => x.classList.remove('on'));
        sw.classList.add('on');
        onUpdate?.({ color: c });
      });
      if (c === item.color) sw.classList.add('on');
      colors.appendChild(sw);
    });
    colWrap.appendChild(colors);
    row.appendChild(colWrap);

    // DELETE — в строке Identification (как в скелете); подтверждение вторым нажатием.
    if (onDelete) {
      const label = kind === 'strip' ? 'DELETE' : 'DELETE';
      const del = el('button', 'cfg-danger cfg-id-del', label);
      del.title = kind === 'strip' ? 'Delete channel'
                : kind === 'bus'   ? 'Delete subgroup'
                : kind === 'aux'   ? 'Delete AUX bus'
                : kind === 'fx'    ? 'Delete FX channel' : 'Delete';
      let armed = false, tmr = 0;
      del.addEventListener('click', () => {
        if (!armed) {
          armed = true;
          del.textContent = 'CLICK AGAIN';
          del.classList.add('armed');
          clearTimeout(tmr);
          tmr = setTimeout(() => {
            if (!del.isConnected) return;
            armed = false; del.textContent = label; del.classList.remove('armed');
          }, 4000);
          return;
        }
        clearTimeout(tmr);
        armed = false;
        onDelete(item);
      });
      row.appendChild(del);
    }

    sec.appendChild(row);
  }

  // ===================== 2. IN / OUT (3 колонки) =====================
  {
    const sec = section('In / Out', 'cfg-sec-io');
    const cols = el('div', 'io-cols');

    // ---- колонка 1: режим, источник, фаза, трим ----
    const c1 = el('div', 'io-col io-col-in');
    if (kind === 'strip' || kind === 'aux') {
      const cb = el('span', 'chk' + (item.stereo ? ' on' : ''));
      cb.append(el('span', 'chk-box'),
        document.createTextNode(kind === 'aux'
          ? 'Stereo (two linked outputs)'
          : 'Stereo (two linked inputs)'));
      cb.addEventListener('click', () => {
        const on = !cb.classList.contains('on');
        cb.classList.toggle('on', on);
        item.stereo = on;
        onUpdate?.({ stereo: on });
      });
      c1.appendChild(cb);
    }
    if (kind === 'strip') {
      const fld = el('div', 'cfg-field');
      fld.appendChild(el('span', 'cfg-label', 'Input source'));
      const inp = el('select', 'cfg-select');
      inp.append(el('option', null, 'None'));
      const cur = item.input ?? -1;
      const PL_BASE = 1000, PL_MAX = 32;
      const devCount = Math.max(8, Math.min(64, window.__mixgInCh || 8));
      let count = Math.max(devCount, (cur >= 0 && cur < PL_BASE) ? cur + (item.stereo ? 2 : 1) : 0);
      for (let i = 0; i < count; ++i) {
        const o = el('option', null, `In ${i + 1}` + (item.stereo ? ` + ${i + 2}` : ''));
        o.value = String(i);
        if (i === cur) o.selected = true;
        inp.appendChild(o);
      }
      const plCh = window.__mixgPlayerChannels || 0;
      if (plCh > 0 || cur >= PL_BASE) {
        const n = Math.max(plCh, cur >= PL_BASE ? (cur - PL_BASE + 1) : 0, 1);
        for (let k = 0; k < Math.min(n, PL_MAX); ++k) {
          const v = PL_BASE + k;
          const o = el('option', null, `Player ${k + 1}`);
          o.value = String(v);
          if (v === cur) o.selected = true;
          inp.appendChild(o);
        }
      }
      if (cur < 0) inp.firstChild.selected = true;
      inp.addEventListener('change', () => {
        const v = inp.value === 'None' ? -1 : Number(inp.value);
        onUpdate?.({ input: v });
      });
      fld.appendChild(inp);
      c1.appendChild(fld);

      const ph = el('span', 'chk' + (item.phase ? ' on' : ''));
      ph.append(el('span', 'chk-box'), document.createTextNode('Phase invert'));
      ph.addEventListener('click', () => {
        const on = !ph.classList.contains('on');
        ph.classList.toggle('on', on);
        onUpdate?.({ phase: on });
      });
      c1.appendChild(ph);
    }
    if (kind !== 'master') {
      const tf = el('div', 'cfg-field cfg-trim');
      tf.appendChild(el('span', 'cfg-label', 'Trim'));
      const trimKnob = makeKnob({
        min: -24, max: 24, value: item.trim ?? 0, size: window.innerHeight <= 640 ? 32 : KNOB_SIZE, label: 'Trim', unit: 'dB',
        hint: 'Input trim before chain',
        onChange: (v) => onUpdate?.({ trim: Math.round(v * 10) / 10 }),
      });
      tf.appendChild(trimKnob);
      c1.appendChild(tf);
    }
    cols.appendChild(c1);

    // ---- колонка 2: DELAY (3 кноба: MS / METERS / FOOTS — одна величина) ----
    const c2 = el('div', 'io-col io-col-delay');
    if (kind !== 'master') {
      c2.appendChild(el('div', 'cfg-label', 'Delay'));
      const dMs = item.inputDelay ?? 0;
      const SPEED = 343.0;
      const mDist = (ms) => ms / 1000 * SPEED;
      const ftDist = (ms) => mDist(ms) / 0.3048;
      let dSendTimer = 0, dLastSent = dMs;
      const sendDelay = (ms) => {
        clearTimeout(dSendTimer);
        dSendTimer = setTimeout(() => {
          if (Math.abs(ms - dLastSent) < 0.001) return;
          dLastSent = ms;
          onUpdate?.({ input_delay_ms: Math.round(ms * 10) / 10 });
        }, 60);
      };
      const knobs = el('div', 'io-knobs');
      // Кноб сам рисует подпись и значение (nk-lbl/nk-val) — отдельные
      // подписи не добавляем; размер — компактный, чтобы 3 шт. влезли.
      const DK = window.innerHeight <= 640 ? 32 : Math.round(KNOB_SIZE * 0.68);
      const mkKn = (label, unit, get, set) => {
        const k = makeKnob({
          min: 0, max: get.max, value: get.v, size: DK, label,
          step: get.step, pixelsForFull: 1400, curve: 2.2,
          format: (x) => get.fmt(x),
          hint: `Input delay — ${label.toLowerCase()}`,
          onChange: (v) => { set(v); },
        });
        knobs.appendChild(k);
        return { update: (v) => { get.v = v; } };
      };
      const msK = mkKn('MS', 'ms', { v: dMs, max: 500, step: 0.1, fmt: x => `${x.toFixed(1)}` },
        (v) => { const ms = v; sendDelay(ms); });
      const mK = mkKn('METERS', 'm', { v: mDist(dMs), max: mDist(500), step: 0.01, fmt: x => x.toFixed(2) },
        (v) => { const ms = v / SPEED * 1000; sendDelay(ms); });
      const ftK = mkKn('FOOTS', 'ft', { v: ftDist(dMs), max: ftDist(500), step: 0.01, fmt: x => x.toFixed(2) },
        (v) => { const ms = v * 0.3048 / SPEED * 1000; sendDelay(ms); });
      // Обновление остальных кнобов при вращении любого — единая величина.
      const syncKnobs = (ms) => {
        [msK, mK, ftK].forEach(k => k.update && k.update(ms));
      };
      c2.appendChild(knobs);
    } else {
      c2.appendChild(el('div', 'cfg-label', 'Delay'));
    }
    cols.appendChild(c2);

    // ---- колонка 3: OUTPUT — вертикальный список ----
    const c3 = el('div', 'io-col io-col-out');
    c3.appendChild(el('div', 'cfg-label', 'Output'));
    const list = el('div', 'out-list');

    const outRow = (label, sub, active, onClick, disabled) => {
      const r = el('button', 'out-row' + (active ? ' on' : '') + (disabled ? ' dis' : ''));
      const dot = el('span', 'out-dot');
      r.append(dot, el('span', 'out-nm', label));
      if (sub) r.appendChild(el('span', 'out-sub', sub));
      if (!disabled) r.addEventListener('click', onClick);
      list.appendChild(r);
      return r;
    };

    if (kind === 'strip') {
      const groups = busItems || [];
      const mk = (label, val, active) => {
        const b = outRow(label, active ? '●' : '', active, () => onUpdate?.({ group: val }));
        return b;
      };
      list.appendChild(el('div', 'out-h', 'MASTER / SUBGROUP'));
      mk('MASTER', -1, !(item.group >= 0));
      groups.forEach((g, i) => mk(g.name || `BUS ${i + 1}`, i, item.group === i));
      if (!groups.length) list.appendChild(el('div', 'out-empty', 'No subgroups yet'));
    } else if (kind === 'bus') {
      list.appendChild(el('div', 'out-h', 'MASTER'));
      outRow('MASTER', item.toMaster === false ? '' : '●', item.toMaster !== false, () => onUpdate?.({ to_master: item.toMaster === false }));
    } else if (kind === 'fx') {
      list.appendChild(el('div', 'out-h', 'MASTER'));
      outRow('AUDIBLE IN MASTER', item.toMaster ? '●' : '', !!item.toMaster, () => onUpdate?.({ to_master: !item.toMaster }));
    } else if (kind === 'aux') {
      // Матричный режим (post-master) + точка съёма мастера + физвыходы AUX.
      list.appendChild(el('div', 'out-h', 'MATRIX'));
      outRow('MATRIX MODE (POST-MASTER)', item.postMaster ? '●' : '', !!item.postMaster,
        () => onUpdate?.({ post_master: !item.postMaster }));
      if (item.postMaster) {
        const srcSel = el('select', 'cfg-select out-sel');
        const opts = [['0', 'POST (AFTER MASTER)'], ['1', 'PRE FADER'],
          ['2', 'PRE SLOT 1'], ['3', 'PRE SLOT 2'], ['4', 'PRE SLOT 3'], ['5', 'PRE SLOT 4'],
          ['6', 'PRE SLOT 5'], ['7', 'PRE SLOT 6'], ['8', 'PRE SLOT 7'], ['9', 'PRE SLOT 8']];
        for (const [v, t] of opts) {
          const o = el('option', null, t);
          o.value = v;
          if (Number(item.matrixSrc ?? 0) === Number(v)) o.selected = true;
          srcSel.appendChild(o);
        }
        srcSel.addEventListener('change', () => onUpdate?.({ matrix_src: Number(srcSel.value) }));
        list.appendChild(srcSel);
      }
      // Задержка выхода AUX (у физвыходов, куда идёт AUX).
      const OUT_AUX_BASE = 2 + 2 * 16;
      const auxId = item.id ?? 0;
      const myOuts = (outs || []).filter(o => {
        const en = o.enabled || [];
        return en[OUT_AUX_BASE + 2 * auxId] || en[OUT_AUX_BASE + 2 * auxId + 1];
      });
      list.appendChild(el('div', 'out-h', 'PHYSICAL OUTPUTS'));
      if (myOuts.length) {
        const dMs = myOuts[0].delayMs ?? 0;
        let oSendTimer = 0, oLastSent = dMs;
        const sendOutDelay = (ms) => {
          clearTimeout(oSendTimer);
          oSendTimer = setTimeout(() => {
            if (Math.abs(ms - oLastSent) < 0.001) return;
            oLastSent = ms;
            for (const o of myOuts) onUpdate?.({ output_delay_ms: Math.round(ms * 10) / 10, output_id: o.id });
          }, 60);
        };
        const outKnob = makeKnob({
          min: 0, max: 500, value: dMs, size: window.innerHeight <= 640 ? Math.round(KNOB_SIZE * 0.6) : KNOB_SIZE, label: 'Out Delay',
          step: 0.1, pixelsForFull: 1400, curve: 2.2,
          format: (x) => `${x.toFixed(1)} ms`,
          hint: 'AUX output delay (0.1 ms step)',
          onChange: (v) => sendOutDelay(v),
        });
        const box = el('div', 'io-kn io-kn-out');
        box.append(outKnob, el('div', 'io-kn-l', 'OUT DELAY'));
        list.appendChild(box);
        myOuts.forEach(o => outRow(`OUT ${(o.phys ?? o.id) + 1}`, 'AUX', true, () => {}));
      } else {
        list.appendChild(el('div', 'out-empty', 'AUX is not patched to any physical output (SETTINGS → ROUTING → OUT)'));
      }
    } else if (kind === 'master') {
      list.appendChild(el('div', 'out-h', 'MONO BUS (M/C)'));
      const mmMode = monoMode || 0;
      const sel = el('select', 'cfg-select out-sel');
      [['Off', 0], ['Mono (L+R)/2', 1], ['Difference (L−R)/2', 2]].forEach(([n, idv]) => {
        const o = el('option', null, n); o.value = String(idv);
        if (idv === mmMode) o.selected = true; sel.appendChild(o);
      });
      sel.addEventListener('change', () => onUpdate?.({ mono_mode: Number(sel.value) }));
      list.appendChild(sel);
    }
    c3.appendChild(list);
    cols.appendChild(c3);

    sec.appendChild(cols);
  }

  // ===================== 3. MUTE GROUP =====================
  if (kind === 'strip' || kind === 'bus' || kind === 'aux' || kind === 'fx') {
    const sec = section('Mute group', 'cfg-sec-mg');
    const row = el('div', 'cfg-btnrow cfg-btnrow-grp');
    const mk = (label, val, active) => {
      const b = el('button', 'cfg-btn cfg-btn-sm' + (active ? ' on' : ''), label);
      b.addEventListener('click', () => onUpdate?.({ mute_group: val }));
      return b;
    };
    row.appendChild(mk('—', -1, (item.muteGroup ?? -1) < 0));
    for (let g = 0; g < 8; ++g) row.appendChild(mk(String(g + 1), g, item.muteGroup === g));
    sec.appendChild(row);
  }

  return wrap;
}

/* ---------- Окно EDIT ---------- */
/* Вкладки EDIT (CFG · СЛОТ1…N) — отдельно от содержимого, чтобы их можно было
   рисовать в subtop (см. buildEditTabsSubtop). renderEditScreen зовёт эту же
   функцию и вставляет в центр, если showTabsInline=true. */
/* ---------- Короткие имена слотов ----------
   Используются в заголовках вкладок EDIT: «1:Generator», «2:Gate», «3:Empty».
   Типы — как в /api/plugins (natives[].type); CLAP — тип «clap:<id>». */
export const SLOT_NAMES = {
  gen: 'Generator', eq8: 'EQ8', gate: 'Gate', comp: 'Comp', rcomp: 'R_COMPRESSOR',
  delay: 'Delay', delayfx: 'DelayFX', reverb: 'Reverb',
  lsplimiter: 'LSP Lim',
  lspeq16: 'LSP PEQ', lspgeq32: 'LSP GEQ', lspmbcomp: 'LSP MBC',
  lspdeesser: 'LSP DeEss', calfchorus: 'Calf Chorus', calfphaser: 'Calf Phaser',
  dfhall: 'DF Hall', dfroom: 'DF Room', dfearly: 'DF Early', dfplate: 'DF Plate',
  ampforge: 'AmpForge',
  ircab: 'Cabinet IR', ampsim: 'Amp Sim', svtpreamp: 'SVT Preamp',
};

export function slotShortName(slot) {
  if (!slot || !slot.type) return 'Empty';
  if (slot.type.startsWith('clap:')) {
    // У CLAP-слотов есть плагин id — показываем его коротко (без префикса).
    const id = slot.type.slice(5);
    return slot.pluginName || id.split('.').pop() || 'CLAP';
  }
  return SLOT_NAMES[slot.type] || slot.type;
}

export function buildEditTabs(screen, {
  onTabChange, onSlotReplace, onSlotClear, onSlotToggleBypass,
  onSlotMoveLeft, onSlotMoveRight, slotsEnabled = true, slots = []
} = {}) {
  const tabs = el('div', 'edit-tabs');
  const nSlots = slotsEnabled ? (screen.editSlots ?? 8) : 0;
  // Заголовок слота — «<номер>:<Имя>» (1:Generator, 2:Gate, 3:Empty).
  const tabNames = ['CFG', ...Array.from({ length: nSlots },
    (_, i) => `${i + 1}:${slotShortName(slots[i])}`)];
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
  return tabs;
}

export function renderEditScreen({
  screen, session, activeIndex, onSelectIndex, onSlotPick, onSlotSkip, onTabChange,
  onSlotReplace, onSlotClear, onSlotToggleBypass, onSlotParam, onCfgChange,
  cfgKindOf, cfgBusItems, cfgOuts, clapParamLoader, onEntityDelete,
  onSlotMoveLeft, onSlotMoveRight, meterOf, onEditParam,
  templateScreen, onAddChannel, slotsEnabled = true,
  scSources, onSidechain, showTabsInline = true, onPresetLoaded, toast,
  chainItems, onChainSelect,
}) {
  const root = el('div', 'edit-screen');

  // Активный объект и его зона
  const kind = session.kind || 'channels';
  const items = session.items || [];
  const item = items[activeIndex] || items[0] || { name: '—' };
  // Тип сущности для CFG: канал/сабгруппа/AUX/FX определяет набор полей.
  const itemKind = cfgKindOf ? cfgKindOf(item) : 'strip';
  // Id для API слотов: у мастера своего id нет — всегда 0 (иначе ch=undefined →
  // /api/slot/* возвращает пусто: нет ни параметров, ни полос АЧХ).
  const chId = (item && item.id != null) ? item.id : 0;

  // ---- каркас: [левый стрип] [центр: вкладки+панель+селектор] [мастер] ----
  const leftCol = el('div', 'edit-col-left');
  const center  = el('div', 'edit-col-center');
  const rightCol = el('div', 'edit-col-right');
  // Хелпер сборки живого ctx для стрипа (канал слева / мастер справа).
  // УНИВЕРСАЛЬНЫЙ СТРИП: ctx собирает дескриптор (KIND×VIEW=edit), а не
  // ручная копия в edit-screen. Кэш живёт в makeMixCtx (liveCtx).
  const liveCtx = new Map();
  const makeCtx = (it, zk) => makeMixCtx({
    item: it,
    kind: zk,          // zone kind: channels|subgroup|aux|fx|master
    liveCtx,
    onParam: (item_, kind_, param, v) => onEditParam?.(item_, param, v),
    meterOf,
  });

  // ---- вкладки ----
  // Вкладки строятся всегда (нужна навигация по слотам в subtop-режиме
  // их отдаёт buildEditTabs — с теми же колбэками). При showTabsInline=false
  // эту копию не вставляем в DOM (она живёт только в subtop).
  const tabs = buildEditTabs(screen, {
    onTabChange, onSlotReplace, onSlotClear, onSlotToggleBypass,
    onSlotMoveLeft, onSlotMoveRight, slotsEnabled,
    slots: item.slots || []
  });
  // У мастера нет слотов (в модели их нет) — только CFG.
  const nSlots = slotsEnabled ? (screen.editSlots ?? 8) : 0;
  const activeTab = screen.editActiveTab ?? 0;

  // ---- ЛЕВЫЙ стрип: выбранный объект (как в MIX). Имя вынесено в #chipRail. ----
  const tpl = templateFor(templateScreen || screen, kind);
  const leftStrip = el('div', 'edit-strip');
  leftStrip.appendChild(renderStrip(screen, tpl,
    makeCtx(item, itemKind === 'strip' ? 'channels' : kind === 'subgroup' ? 'subgroup' : kind),
    { hideName: true }));
  leftCol.appendChild(leftStrip);

  // ---- ПРАВЫЙ стрип мастера НЕ рисуем: мастер живёт в глобальной колонке
  // #masterCol (видна во всех режимах). Иначе был бы дубль мастера. ----

  // содержимое выбранной вкладки
  const pane = el('div', 'edit-pane');
  if (activeTab === 0) {
    pane.appendChild(cfgPane(item, itemKind, {
      busItems: cfgBusItems,
      outs: cfgOuts,
      monoMode: session.monoMaster ? session.monoMaster.mode : 0,
      onUpdate: patch => onCfgChange?.(item, patch),
      onDelete: onEntityDelete
    }));
  } else {
    const slotIdx = activeTab - 1;
    const slot = (item.slots || [])[slotIdx];
    if (!slot || !slot.type) {
      pane.appendChild(emptySlotCard(slotIdx,
        () => onSlotPick && onSlotPick(slotIdx),
        () => onSlotSkip && onSlotSkip(slotIdx)));
    }
    // Панель пресетов плагина (для любого непустого слота: native и CLAP).
    if (slot && slot.type) {
      pane.appendChild(makePresetBar({
        type: slot.type, kind: itemKind, ch: chId, slotIdx,
        onLoaded: () => onPresetLoaded?.(item, slotIdx),
        toast,
      }));
    }
    if (!slot || !slot.type) {
      // пустой слот — уже нарисован выше
    } else if (slot.type.startsWith('clap:')) {
      // AmpForge (реальный CLAP-плагин): свой pedalboard-UI вместо списка.
      if (slot.type.includes('com.ampforge.headless') && clapParamLoader) {
        const holder = el('div', 'native-wrap');
        holder.appendChild(el('div', 'clap-loading', 'Loading parameters…'));
        pane.appendChild(holder);
        const kindCode = itemKind;
        const setParam = (idx, v) => onSlotParam?.(item, slotIdx, idx, v);
        Promise.resolve(clapParamLoader(item, slotIdx, kindCode)).then((list) => {
          if (!holder.isConnected) return;
          holder.innerHTML = '';
          const card = renderAmpForge({ params: list || [], setParam,
            onBypass: onSlotToggleBypass ? on => onSlotToggleBypass(slotIdx, on) : null,
            bypass: !!slot.bypass, kind: kindCode, ch: chId, slotIdx, host: holder });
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
        holder.appendChild(el('div', 'clap-loading', 'Loading parameters…'));
        pane.appendChild(holder);
        const kindCode = itemKind;
        const setParam = (idx, v) => onSlotParam?.(item, slotIdx, idx, v);
        Promise.resolve(clapParamLoader ? clapParamLoader(item, slotIdx, kindCode) : [])
          .then((list) => {
            if (!holder.isConnected) return;
            holder.innerHTML = '';
            const params = (list || []).map(p => ({ ...p, value: p.value ?? p.def }));
            const labels = { lsplimiter: 'LSP Limiter', lspeq16: 'LSP Parametric EQ', lspgeq32: 'LSP Graphic EQ', lspmbcomp: 'LSP Multiband Comp', lspdeesser: 'LSP De-esser', calfchorus: 'Calf Chorus', calfphaser: 'Calf Phaser' };
            const render = slot.type === 'lspeq16' ? renderLspEq
                         : slot.type === 'lspgeq32' ? renderLspGraphicEq
                         : slot.type === 'lspmbcomp' ? renderLspMb
                         : slot.type.startsWith('calf') ? renderCalf
                         : renderLsp;
            holder.appendChild(render({ params, setParam,
              onBypass: onSlotToggleBypass ? on => onSlotToggleBypass(slotIdx, on) : null,
              bypass: !!slot.bypass, kind: kindCode, ch: chId, slotIdx, host: holder,
              label: labels[slot.type] || 'LSP', type: slot.type }));
            // Сайдчейн-источник для детекторных LSP-ядер (комп, MB-комп).
            if (scSources && onSidechain && slot.type === 'lspmbcomp') {
              const scp = sidechainPane({ slot, kind: kindCode, itemId: item.id, slotIdx, sources: scSources, onSc: onSidechain });
              if (scp) holder.appendChild(scp);
            }
          })
          .catch(() => { holder.innerHTML = ''; holder.appendChild(simpleNative()); });
      } else if (slot.type === 'dfhall' || slot.type === 'dfroom' || slot.type === 'dfearly' || slot.type === 'dfplate') {
        const holder = el('div', 'native-wrap');
        holder.appendChild(el('div', 'clap-loading', 'Loading parameters…'));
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
                             kind: itemKind, ch: chId, slotIdx, host: holder, label: dfLabels[slot.type] };
            holder.appendChild(slot.type === 'dfhall' ? renderDragonfly(common) : renderDragonflyGeneric(common));
          })
          .catch(() => { holder.innerHTML = ''; holder.appendChild(simpleNative()); });
      } else if (slot.type === 'eq8' || slot.type === 'gate' || slot.type === 'comp' || slot.type === 'rcomp' || slot.type === 'ampforge' || slot.type === 'ircab' || slot.type === 'ampsim' || slot.type === 'svtpreamp') {
        const holder = el('div', 'native-wrap');
        holder.appendChild(el('div', 'clap-loading', 'Loading parameters…'));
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
                  bypass: !!slot.bypass, kind: kindCode, ch: chId, slotIdx, host: holder,
                  sc: slot.sc, scSources, onSidechain });
            } else if (slot.type === 'ampforge') {
              card = renderAmpForge({ params, setParam, onBypass: bypassArg,
                  bypass: !!slot.bypass, kind: kindCode, ch: chId, slotIdx, host: holder });
            } else if (slot.type === 'ircab') {
              card = renderCabIr({ params, setParam, onBypass: bypassArg,
                  bypass: !!slot.bypass, kind: kindCode, ch: chId, slotIdx, host: holder });
            } else if (slot.type === 'ampsim') {
              card = renderAmpSim({ params, setParam, onBypass: bypassArg,
                  bypass: !!slot.bypass, kind: kindCode, ch: chId, slotIdx, host: holder });
            } else if (slot.type === 'svtpreamp') {
              card = renderSvt({ params, setParam, onBypass: bypassArg,
                  bypass: !!slot.bypass, kind: kindCode, ch: chId, slotIdx, host: holder });
            } else if (slot.type === 'comp') {
              card = renderComp({ params, setParam, onBypass: bypassArg,
                  bypass: !!slot.bypass, kind: kindCode, ch: chId, slotIdx, host: holder,
                  sc: slot.sc, scSources, onSidechain });
            } else if (slot.type === 'rcomp') {
              card = renderRcomp({ params, setParam, onBypass: bypassArg,
                  bypass: !!slot.bypass, kind: kindCode, ch: chId, slotIdx, host: holder,
                  sc: slot.sc, scSources, onSidechain });
            } else {
              card = renderGate({ params, setParam, onBypass: bypassArg,
                  bypass: !!slot.bypass, kind: kindCode, ch: chId, slotIdx, host: holder,
                  sc: slot.sc, scSources, onSidechain });
            }
            holder.appendChild(card);
            // Сайдчейн — для детекторных ядер (gate/comp/MB-комп). У eq8
            // сайдчейн встроен в панель динамической полосы (см. native-eq8.js).
            if (scSources && onSidechain && slot.type === 'lspmbcomp') {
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
  // Сборка центральной колонки: вкладки сверху, панель снизу.
  // При showTabsInline=false вкладки рисуются в subtop (см. buildEditTabs)
  // — тогда здесь не дублируем их.
  if (showTabsInline !== false) center.append(tabs, pane);
  else center.append(pane);

  // ---- Цепочка каналов (под панелью, в колонке центра) ----
  // Ряд .ch-name (как низ стрипа) — продолжение стрипов ленты, перекрытое
  // панелью EDIT. Клик выбирает канал; выбранный подсвечен. Только когда
  // показываем список из >1 сущности (в MIX-фильтре это все каналы/шины).
  const chain = chainItems || items;
  if (chain.length > 1) {
    const chan = el('div', 'chan');
    chain.forEach((it) => {
      const idx = items.indexOf(it);
      const chip = el('div', 'chan-strip' + (it === item ? ' sel' : ''));
      chip.style.setProperty('--fc', `var(${it.color || '--a1'})`);
      const nm = el('div', 'chan-name');
      nm.textContent = it.name || (it.id != null ? 'CH' : 'MASTER');
      chip.appendChild(nm);
      chip.addEventListener('click', () => {
        if (onChainSelect) onChainSelect(it);
        else if (idx >= 0) onSelectIndex && onSelectIndex(idx);
      });
      chan.appendChild(chip);
    });
    center.appendChild(chan);
  }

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
    ['Replace plugin', onReplace ? () => onReplace(slotIdx) : null],
    ['Clear slot',   onClear   ? () => onClear(slotIdx)   : null],
    // Порядок обработки важен: гейт до компрессора и наоборот дают разный звук.
    ['Move ◀ left', (onMoveLeft && slotIdx > 0) ? () => onMoveLeft(slotIdx) : null],
    ['Move ▶ right',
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
