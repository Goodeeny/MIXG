/* ==========================================================================
   MIX.G — экраны настройки сервисных групп (вкладки 1..8 в subtop):
     MUTEGROUP — 8 мьют-групп: каждая вкладка = свой набор участников.
                 Кнопки сущностей (каналы/сабгруппы/AUX/FX) — как кнопки
                 групп в панели; клик — назначить/снять (без чекбоксов).
     VIEWGROUP — 8 вьювгрупп: каждая вкладка = свой набор видимых сущностей
                 и ПОРЯДОК их отображения в MIX (индексы на кнопках).
                 Клик — включить/выключить сущность; выбранные получают
                 порядковые индексы 1..N в порядке выбора.

   Модуль только рисует; сеть/состояние — в index.html (колбэками).
   ========================================================================== */

const el = (tag, cls, html) => {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  if (html != null) e.innerHTML = html;
  return e;
};

/* Секции сущностей: подпись + список + ключ зоны (для вьювгрупп). */
const SECTIONS = (strips, buses, auxes, fx) => [
  ['CHANNELS',  strips, 'strip',    'channels'],
  ['SUBGROUPS', buses,  'bus',      'subgroup'],
  ['FX',        fx,     'fx',       'fx'],
  ['AUX',       auxes,  'aux',      'aux'],
];

/* ---------- MUTEGROUP ---------- */
/**
 * @param {object} p
 * @param {Array<{id:number,toggle:boolean,muted:boolean,members:Array}>} p.groups
 * @param {number} p.active                    индекс выбранной группы (0..7)
 * @param {(g:number)=>void} p.onSelectGroup
 * @param {(g:number,on:boolean)=>void} p.onToggle
 * @param {(kind:'strip'|'bus'|'aux'|'fx', id:number, g:number)=>void} p.onAssign  g=-1 снять
 * @param {(kind:'strip'|'bus'|'aux'|'fx', id:number)=>void} p.onOpen
 * @param {Array} p.strips, p.buses, p.auxes, p.fx
 * @param {HTMLElement|null} p.tabsHost   куда вставить ряд вкладок (subtop)
 */
export function renderMuteGroupScreen({
  groups = [], active = 0, onSelectGroup, onToggle, onAssign, onOpen,
  strips = [], buses = [], auxes = [], fx = [],
  tabsHost = null,
}) {
  const root = el('div', 'grp-screen');
  const g = Math.max(0, Math.min(7, active | 0));
  const cur = groups.find(x => x.id === g) || { id: g, toggle: false, muted: false, members: [] };
  const members = new Set((cur.members || []).map(m => `${m.kind}:${m.id}`));

  // --- ряд групп: 8 вкладок (в subtop, если передан tabsHost; иначе в теле) ---
  const row = el('div', 'grp-tabs grp-tabs-vt' + (tabsHost ? '' : ' grp-btns'));
  for (let id = 0; id < 8; ++id) {
    const st = groups.find(x => x.id === id) || { toggle: false, muted: false, members: [] };
    const n = (st.members || []).length;
    const b = el('button', 'grp-tab' + (id === g ? ' active' : '') + (st.muted ? ' muted' : ''),
      `${id + 1}${n ? `<span class="grp-n">${n}</span>` : ''}`);
    b.title = `Mute group ${id + 1}: ${n} member(s) · ${st.muted ? 'muted' : 'active'}`;
    b.addEventListener('click', () => onSelectGroup?.(id));
    row.appendChild(b);
  }
  (tabsHost || root).appendChild(row);

  // --- выделенная группа: переключатель «заглушить группу» ---
  const head = el('div', 'grp-head');
  head.appendChild(el('span', 'grp-title', `Mute group ${g + 1}`));
  const tg = el('button', 'grp-toggle' + (cur.toggle ? ' on' : ''), cur.toggle ? 'MUTED' : 'MUTE GROUP');
  tg.title = 'Mute all members of the group';
  tg.addEventListener('click', () => onToggle?.(g, !cur.toggle));
  head.appendChild(tg);
  if (cur.muted && !cur.toggle) head.appendChild(el('span', 'grp-hint', 'muted via member MUTE'));
  head.appendChild(el('span', 'grp-hint', `members: ${members.size}`));
  root.appendChild(head);

  // --- кнопки сущностей по секциям (клик — назначить/снять; без чекбоксов) ---
  for (const [label, list, kind] of SECTIONS(strips, buses, auxes, fx)) {
    if (!list.length) continue;
    const sec = el('div', 'grp-secup');
    sec.appendChild(el('div', 'grp-sec', label));
    const grid = el('div', 'grp-grid');
    for (const it of list) {
      const on = members.has(`${kind}:${it.id}`);
      const b = el('button', 'grp-cell' + (on ? ' on' : ''), it.name || `${label} ${(it.id ?? 0) + 1}`);
      if (it.color) b.style.setProperty('--fc', `var(${it.color})`);
      b.title = (it.name || '') + ' — ' + (on ? 'remove from group' : `assign to group ${g + 1}`);
      b.addEventListener('click', () => onAssign?.(kind, it.id, on ? -1 : g));
      b.addEventListener('dblclick', () => onOpen?.(kind, it.id));
      grid.appendChild(b);
    }
    sec.appendChild(grid);
    root.appendChild(sec);
  }
  if (!strips.length && !buses.length && !auxes.length && !fx.length)
    root.appendChild(el('div', 'grp-empty', 'No channels/subgroups/AUX/FX — create in SETTINGS → CFG'));

  return root;
}

/* ---------- SUBGROUP ASSIGN (долгий тап по SUBGROUP в верхнем меню) ----------
 * Как редактор MUTEGROUP/VIEWGROUP: в subtop — вкладки существующих сабгрупп
 * (1..N), ниже — сетка каналов. Клик по каналу — назначить/снять в выбранную
 * сабгруппу (один канал — одна сабгруппа: назначение в другую переназначает). */
/**
 * @param {object} p
 * @param {Array<{id:number,name:string}>} p.buses
 * @param {Array<{id:number,name:string,group:number}>} p.channels  group=-1 — мастер
 * @param {number} p.active            выбранная сабгруппа (индекс в buses)
 * @param {(i:number)=>void} p.onSelectBus
 * @param {(chId:number, g:number)=>void} p.onAssign   g=-1 — снять (в мастер)
 * @param {(chId:number)=>void} p.onOpen
 * @param {HTMLElement|null} p.tabsHost  куда вставить ряд вкладок (subtop)
 */
export function renderSubgroupScreen({
  buses = [], channels = [], active = 0, onSelectBus, onAssign, onOpen,
  tabsHost = null,
}) {
  const root = el('div', 'grp-screen sg-screen');
  const g = Math.max(0, Math.min(Math.max(0, buses.length - 1), active | 0));
  const cur = buses[g] || null;

  // --- вкладки сабгрупп (в subtop): зелёная гамма, активная — ярче ---
  const row = el('div', 'grp-tabs grp-tabs-vt sg-tabs' + (tabsHost ? '' : ' grp-btns'));
  if (!buses.length) {
    row.appendChild(el('span', 'grp-empty', 'NO SUBGROUPS — CREATE IN SETTINGS → CFG'));
  }
  for (let i = 0; i < buses.length; ++i) {
    const b = buses[i];
    const n = channels.filter(c => c.group === b.id).length;
    const t = el('button', 'grp-tab sg-tab' + (i === g ? ' active' : ''),
      `${b.name || ('BUS ' + (b.id + 1))}${n ? `<span class="grp-n">${n}</span>` : ''}`);
    t.title = `${b.name || ('BUS ' + (b.id + 1))}: ${n} channel(s)`;
    t.addEventListener('click', () => onSelectBus?.(i));
    row.appendChild(t);
  }
  (tabsHost || root).appendChild(row);

  // --- заголовок выбранной группы ---
  if (cur) {
    const head = el('div', 'grp-head');
    head.appendChild(el('span', 'grp-title', (cur.name || ('BUS ' + (cur.id + 1))).toUpperCase()));
    const n = channels.filter(c => c.group === cur.id).length;
    head.appendChild(el('span', 'grp-hint', `CHANNELS: ${n}`));
    root.appendChild(head);
  }

  // --- сетка каналов: клик — назначить в выбранную сабгруппу / снять ---
  if (cur) {
    const sec = el('div', 'grp-secup');
    sec.appendChild(el('div', 'grp-sec', 'CHANNELS'));
    const grid = el('div', 'grp-grid');
    if (!channels.length) grid.appendChild(el('div', 'grp-empty', 'NO CHANNELS'));
    for (const ch of channels) {
      const here = ch.group === cur.id;
      const other = ch.group != null && ch.group >= 0 && ch.group !== cur.id && buses.some(b => b.id === ch.group);
      const b = el('button', 'grp-cell' + (here ? ' on' : ''),
        ch.name || `CH ${(ch.id ?? 0) + 1}`);
      if (ch.color) b.style.setProperty('--fc', `var(${ch.color})`);
      b.title = here ? 'In this subgroup — click to unassign (to master)'
        : other ? 'In another subgroup — click to move here' : 'Click to assign to this subgroup';
      b.addEventListener('click', () => onAssign?.(ch.id, here ? -1 : cur.id));
      b.addEventListener('dblclick', () => onOpen?.(ch.id));
      grid.appendChild(b);
    }
    sec.appendChild(grid);
    root.appendChild(sec);
  }

  return root;
}

/* ---------- VIEWGROUP ----------
 * Модель: state.ids = {zone:[ids]} — whitelist выбранных, порядок массива =
 * порядок показа в MIX/EDIT. Пустой (или отсутствующий) zone = никто не выбран.
 */
/**
 * @param {object} p
 * @param {object} p.state    { ids:{zone:[ids]} }
 * @param {(zone:string, it:object, show:boolean)=>void} p.onToggle  вкл/выкл сущность
 * @param {(zone:string, it:object)=>void} p.onOpen
 * @param {Array} p.strips, p.buses, p.auxes, p.fx
 */
export function renderViewGroupScreen({
  state = {}, strips = [], buses = [], auxes = [], fx = [],
  onToggle, onOpen,
}) {
  const root = el('div', 'grp-screen vg-screen');
  const ZONES = [
    ['channels', 'CHANNELS',  strips, 'strip'],
    ['subgroup', 'SUBGROUPS', buses,  'bus'],
    ['fx',       'FX',        fx,     'fx'],
    ['aux',      'AUX',       auxes,  'aux'],
  ];
  const idsOf = (zone) => {
    const a = state && state.ids ? state.ids[zone] : null;
    return Array.isArray(a) ? a : [];
  };

  root.appendChild(el('div', 'grp-hint',
    'Click a button to include the entity in the view group (number = display order in MIX/EDIT). ' +
    'Click again to remove. Empty group shows nothing.'));

  for (const [zone, label, list] of ZONES) {
    if (!list.length) continue;
    const ids = idsOf(zone);
    const order = new Map();
    for (const id of ids) {
      const it = list.find(x => x.id === id);
      if (it && !order.has(id)) order.set(id, order.size + 1);
    }
    const seqOf = (id) => order.get(id) || 0;

    const sec = el('div', 'grp-secup');
    sec.appendChild(el('div', 'grp-sec', `${label} · selected ${order.size} of ${list.length}`));
    const grid = el('div', 'grp-grid vg-grid');
    for (const it of list) {
      const seq = seqOf(it.id);
      const on = seq > 0;
      const b = el('button', 'grp-cell vg-cell' + (on ? ' on' : ''), it.name || `${label} ${(it.id ?? 0) + 1}`);
      if (it.color) b.style.setProperty('--fc', `var(${it.color})`);
      if (on) {
        const badge = el('span', 'vg-idx', String(seq));
        b.appendChild(badge);
      }
      b.title = on ? `Remove from view group (position ${seq})` : 'Include in view group';
      b.addEventListener('click', () => onToggle?.(zone, it, !on));
      b.addEventListener('dblclick', () => onOpen?.(zone, it));
      grid.appendChild(b);
    }
    sec.appendChild(grid);
    root.appendChild(sec);
  }
  if (!strips.length && !buses.length && !auxes.length && !fx.length)
    root.appendChild(el('div', 'grp-empty', 'No channels/subgroups/AUX/FX — create in SETTINGS → CFG'));

  return root;
}
