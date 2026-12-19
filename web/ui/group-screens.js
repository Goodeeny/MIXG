/* ==========================================================================
   MIX.G — экраны сервисных кнопок боковой панели:
     MUTEGROUP — 8 мьют-групп: кнопка вкл/выкл каждой группы глушит всех
                 её участников (флаги на движке, fast-path); ниже —
                 какие каналы/шины назначены в выделенную группу.
     VIEWGROUP — какие сущности (каналы/шины/FX/AUX) и в каком порядке
                 показываются в MIX/EDIT; состояние хранится в localStorage.

   Модуль только рисует; сеть и сессия — в index.html (колбэками).
   ========================================================================== */

const el = (tag, cls, html) => {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  if (html != null) e.innerHTML = html;
  return e;
};

const GROUP_TITLES = ['1', '2', '3', '4', '5', '6', '7', '8'];

/* ---------- MUTEGROUP ---------- */
/**
 * @param {object} p
 * @param {Array<{id:number,toggle:boolean,muted:boolean,members:Array}>} p.groups
 * @param {number} p.active                    индекс выбранной группы (0..7)
 * @param {(g:number)=>void} p.onSelectGroup
 * @param {(g:number,on:boolean)=>void} p.onToggle
 * @param {(kind:'strip'|'bus', id:number, g:number)=>void} p.onAssign
 * @param {(kind:'strip'|'bus', id:number)=>void} p.onOpen
 * @param {Array} p.strips  session.strips
 * @param {Array} p.buses   session.buses
 */
export function renderMuteGroupScreen({
  groups = [], active = 0, onSelectGroup, onToggle, onAssign, onOpen,
  strips = [], buses = [],
}) {
  const root = el('div', 'grp-screen');
  const g = Math.max(0, Math.min(7, active | 0));
  const cur = groups.find(x => x.id === g) || { id: g, toggle: false, muted: false, members: [] };
  const members = new Set((cur.members || []).map(m => `${m.kind}:${m.id}`));

  // --- ряд групп (8 кнопок) ---
  const row = el('div', 'grp-btns');
  const mkGroupBtn = (id) => {
    const st = groups.find(x => x.id === id) || { toggle: false, muted: false, members: [] };
    const n = (st.members || []).length;
    const b = el('button', 'grp-btn' + (st.muted ? ' muted' : ''), `${GROUP_TITLES[id]}${n ? `<span class="grp-n">${n}</span>` : ''}`);
    b.classList.toggle('on', id === g);
    b.title = `Мьют-группа ${id + 1}: ${n} уч. · ${st.muted ? 'заглушена' : 'активна'}`;
    b.addEventListener('click', () => onSelectGroup?.(id));
    return b;
  };
  for (let id = 0; id < 8; ++id) row.appendChild(mkGroupBtn(id));
  root.appendChild(row);

  // --- выделенная группа: переключатель «заглушить группу» ---
  const head = el('div', 'grp-head');
  head.appendChild(el('span', 'grp-title', `Мьют-группа ${g + 1}`));
  const tg = el('button', 'grp-toggle' + (cur.toggle ? ' on' : ''), cur.toggle ? 'MUTED' : 'MUTE GROUP');
  tg.title = 'Заглушить всех участников группы (кнопка на движке)';
  tg.addEventListener('click', () => onToggle?.(g, !cur.toggle));
  head.appendChild(tg);
  if (cur.muted && !cur.toggle) head.appendChild(el('span', 'grp-hint', 'заглушена через MUTE участника'));
  root.appendChild(head);

  // --- таблица участников: каналы и сабгруппы ---
  const tbl = el('div', 'grp-table');
  const mkRow = (kind, it, name) => {
    const on = members.has(`${kind}:${it.id}`);
    const tr = el('div', 'grp-row' + (on ? ' on' : ''));
    const nm = el('div', 'grp-name', name);
    nm.style.color = `var(${it.color || '--a1'})`;
    nm.addEventListener('click', () => onOpen?.(kind, it.id));
    nm.title = 'Открыть EDIT';
    const cb = el('button', 'grp-chk' + (on ? ' on' : ''), on ? '✓' : '');
    cb.title = on ? 'Убрать из группы' : 'Назначить в группу';
    cb.addEventListener('click', (e) => {
      e.stopPropagation();
      onAssign?.(kind, it.id, on ? -1 : g);
    });
    tr.append(nm, cb);
    return tr;
  };
  const addSection = (label, list, kind) => {
    if (!list.length) return;
    tbl.appendChild(el('div', 'grp-sec', label));
    for (const it of list) tbl.appendChild(mkRow(kind, it, it.name || `${kind === 'strip' ? 'CH' : 'BUS'} ${(it.id ?? 0) + 1}`));
  };
  addSection('КАНАЛЫ', strips, 'strip');
  addSection('САБГРУППЫ', buses, 'bus');
  if (!strips.length && !buses.length) tbl.appendChild(el('div', 'grp-empty', 'Нет каналов/сабгрупп — создайте в SETTINGS → CFG'));
  root.appendChild(tbl);

  return root;
}

/* ---------- VIEWGROUP ---------- */
/**
 * @param {object} p
 * @param {object} p.state     { groups:{mix:null|{channels:[],subgroup:[],aux:[],fx:[]}}, order:{...} }
 * @param {(zone:string, ids:Array<number>|null)=>void} p.onSet   применить порядок/состав зоны
 * @param {(zone:string)=>void} p.onReset
 * @param {(zone:string, item:object, dir:-1|1)=>void} p.onMove
 * @param {(zone:string, item:object, on:boolean)=>void} p.onToggle
 * @param {(zone:string, item:object)=>void} p.onOpen
 * @param {Array} p.strips, p.buses, p.auxes, p.fx
 */
export function renderViewGroupScreen({
  state = {}, strips = [], buses = [], auxes = [], fx = [],
  onSet, onReset, onMove, onToggle, onOpen,
}) {
  const root = el('div', 'vg-screen');
  const ZONES = [
    ['channels', 'КАНАЛЫ', strips],
    ['subgroup', 'САБГРУППЫ', buses],
    ['aux', 'AUX', auxes],
    ['fx', 'FX', fx],
  ];

  const bar = el('div', 'vg-bar');
  const hint = el('span', 'grp-hint', 'Отмеченные сущности и их порядок отображаются в MIX/EDIT. Снятые — скрыты.');
  bar.appendChild(hint);
  const resetAll = el('button', 'vg-reset', 'Сбросить всё');
  resetAll.addEventListener('click', () => { for (const [z] of ZONES) onReset?.(z); });
  bar.appendChild(resetAll);
  root.appendChild(bar);

  for (const [zone, label, list] of ZONES) {
    const gs = state.groups || {};
    const sel = gs[zone];   // null = показываем всё (по умолчанию)
    const selSet = sel ? new Set(sel) : null;
    const sec = el('div', 'vg-sec');
    const head = el('div', 'vg-head');
    head.appendChild(el('span', 'grp-title', label));
    const rb = el('button', 'vg-reset', 'Показать все');
    rb.addEventListener('click', () => onReset?.(zone));
    head.appendChild(rb);
    sec.appendChild(head);

    if (!list.length) { sec.appendChild(el('div', 'grp-empty', 'пусто')); root.appendChild(sec); continue; }

    // Порядок показа: сначала выбранные в порядке sel, затем остальные.
    const ordered = [];
    if (sel) {
      for (const id of sel) { const it = list.find(x => x.id === id); if (it) ordered.push(it); }
      for (const it of list) if (!sel.includes(it.id)) ordered.push(it);
    } else {
      for (const it of list) ordered.push(it);
    }
    const rows = el('div', 'grp-table');
    let shown = 0;
    for (const it of ordered) {
      if (selSet && selSet.has(it.id)) shown++;
      const on = !selSet || selSet.has(it.id);
      const idx = sel ? sel.indexOf(it.id) : -1;
      const tr = el('div', 'grp-row' + (on ? ' on' : ''));
      const nm = el('div', 'grp-name', it.name || `${label} ${(it.id ?? 0) + 1}`);
      nm.style.color = `var(${it.color || '--a1'})`;
      nm.addEventListener('click', () => onOpen?.(zone, it));
      // порядок: стрелки вверх/вниз в списке ВЫБРАННЫХ
      const up = el('button', 'vg-arrow', '▲');
      up.title = 'Выше';
      up.disabled = idx <= 0;
      up.addEventListener('click', (e) => { e.stopPropagation(); onMove?.(zone, it, -1); });
      const dn = el('button', 'vg-arrow', '▼');
      dn.title = 'Ниже';
      dn.disabled = idx < 0 || idx >= (sel ? sel.length - 1 : -1);
      dn.addEventListener('click', (e) => { e.stopPropagation(); onMove?.(zone, it, 1); });
      const cb = el('button', 'grp-chk' + (on ? ' on' : ''), on ? '✓' : '');
      cb.title = on ? 'Скрыть из MIX/EDIT' : 'Показать в MIX/EDIT';
      cb.addEventListener('click', (e) => { e.stopPropagation(); onToggle?.(zone, it, !on); });
      tr.append(nm, up, dn, cb);
      rows.appendChild(tr);
    }
    sec.appendChild(rows);
    sec.appendChild(el('div', 'grp-hint', sel ? `показано ${shown} из ${list.length}` : `показаны все (${list.length})`));
    root.appendChild(sec);
  }
  return root;
}
