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
  ['КАНАЛЫ',    strips, 'strip',    'channels'],
  ['САБГРУППЫ', buses,  'bus',      'subgroup'],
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
    b.title = `Мьют-группа ${id + 1}: ${n} участн. · ${st.muted ? 'заглушена' : 'активна'}`;
    b.addEventListener('click', () => onSelectGroup?.(id));
    row.appendChild(b);
  }
  (tabsHost || root).appendChild(row);

  // --- выделенная группа: переключатель «заглушить группу» ---
  const head = el('div', 'grp-head');
  head.appendChild(el('span', 'grp-title', `Мьют-группа ${g + 1}`));
  const tg = el('button', 'grp-toggle' + (cur.toggle ? ' on' : ''), cur.toggle ? 'MUTED' : 'MUTE GROUP');
  tg.title = 'Заглушить всех участников группы';
  tg.addEventListener('click', () => onToggle?.(g, !cur.toggle));
  head.appendChild(tg);
  if (cur.muted && !cur.toggle) head.appendChild(el('span', 'grp-hint', 'заглушена через MUTE участника'));
  head.appendChild(el('span', 'grp-hint', `участников: ${members.size}`));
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
      b.title = (it.name || '') + ' — ' + (on ? 'убрать из группы' : `назначить в группу ${g + 1}`);
      b.addEventListener('click', () => onAssign?.(kind, it.id, on ? -1 : g));
      b.addEventListener('dblclick', () => onOpen?.(kind, it.id));
      grid.appendChild(b);
    }
    sec.appendChild(grid);
    root.appendChild(sec);
  }
  if (!strips.length && !buses.length && !auxes.length && !fx.length)
    root.appendChild(el('div', 'grp-empty', 'Нет каналов/сабгрупп/AUX/FX — создайте в SETTINGS → CFG'));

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
    ['channels', 'КАНАЛЫ',    strips, 'strip'],
    ['subgroup', 'САБГРУППЫ', buses,  'bus'],
    ['fx',       'FX',        fx,     'fx'],
    ['aux',      'AUX',       auxes,  'aux'],
  ];
  const idsOf = (zone) => {
    const a = state && state.ids ? state.ids[zone] : null;
    return Array.isArray(a) ? a : [];
  };

  root.appendChild(el('div', 'grp-hint',
    'Клик по кнопке — включить сущность во вьювгруппе (номер = порядок показа в MIX/EDIT). ' +
    'Повторный клик — убрать. Пустая группа — ничего не показано.'));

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
    sec.appendChild(el('div', 'grp-sec', `${label} · выбрано ${order.size} из ${list.length}`));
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
      b.title = on ? `Убрать из вьювгруппы (позиция ${seq})` : 'Включить во вьювгруппу';
      b.addEventListener('click', () => onToggle?.(zone, it, !on));
      b.addEventListener('dblclick', () => onOpen?.(zone, it));
      grid.appendChild(b);
    }
    sec.appendChild(grid);
    root.appendChild(sec);
  }
  if (!strips.length && !buses.length && !auxes.length && !fx.length)
    root.appendChild(el('div', 'grp-empty', 'Нет каналов/сабгрупп/AUX/FX — создайте в SETTINGS → CFG'));

  return root;
}
