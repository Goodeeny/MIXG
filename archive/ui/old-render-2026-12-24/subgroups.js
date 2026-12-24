/* ==========================================================================
   MIX.G — окно «Сабгруппы» (создание шин + ассиг каналов).

   UX:
     [ + Создать ]  [BUS 1] [BUS 2] ...        ← кнопки созданных сабгрупп
     ─────────────────────────────────────
     (при выборе сабгруппы)  Каналы → в BUS N:
     [CH 1] [CH 2] [CH 3] ...                  ← кнопки всех каналов
     клик по каналу ассигнит его в выбранную сабгруппу; если канал был в
     другой группе — с прежней снимется (переназначение через groupAssign).

   Окно не знает про движок: getData() даёт актуальный снимок, действия —
   колбэки; после действия окно само перестраивается.
   ========================================================================== */

const el = (tag, cls, html) => {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  if (html != null) e.innerHTML = html;
  return e;
};

/**
 * @param {object} o
 * @param {() => {buses:Array, channels:Array}} o.getData
 * @param {(count) => boolean} o.canAdd
 * @param {object} o.handlers { onAdd(name), onAssign(stripId, groupId),
 *                             onRename?(id,name), onRemove?(id) }
 */
export function showSubgroups({ getData, canAdd = () => true, handlers = {} } = {}) {
  const backdrop = el('div', 'pk-backdrop');
  const dlg = el('div', 'pk-dialog sg-dialog');
  const head = el('div', 'pk-head');
  head.append(el('div', 'pk-title', 'Subgroups'));
  const closeBtn = el('button', 'pk-close', '×');
  head.appendChild(closeBtn);
  const err = el('div', 'pk-error');
  const body = el('div', 'sg-body');

  dlg.append(head, body, err);
  backdrop.appendChild(dlg);

  let selBus = null;   // выбранная сабгруппа (id)

  const refresh = () => {
    const { buses = [], channels = [] } = (getData ? getData() : {}) || {};
    body.innerHTML = '';

    // ---- Верх: создать + кнопки существующих сабгрупп ----
    const top = el('div', 'sg-top');
    const addBtn = el('button', 'sg-btn primary', '+ Create');
    addBtn.disabled = !canAdd(buses.length);
    addBtn.addEventListener('click', async () => {
      err.textContent = '';
      try {
        await handlers.onAdd?.(`BUS ${buses.length + 1}`);
        refresh();
      } catch (e) { err.textContent = e?.message || String(e); }
    });
    top.append(addBtn);

    if (!buses.length) {
      top.append(el('span', 'sg-empty', 'No subgroups yet — create the first one.'));
    }
    for (const bus of buses) {
      const b = el('button', 'sg-chip' + (bus.id === selBus ? ' sel' : ''),
                   bus.name || `BUS ${bus.id + 1}`);
      b.style.setProperty('--fc', `var(${bus.color || '--a1'})`);
      b.addEventListener('click', () => {
        selBus = (selBus === bus.id) ? null : bus.id;
        refresh();
      });
      top.append(b);
    }
    body.append(top);

    // ---- Низ: каналы для выбранной сабгруппы ----
    if (selBus != null) {
      const bus = buses.find(b => b.id === selBus);
      const sec = el('div', 'sg-section',
        `Channels → ${bus ? (bus.name || ('BUS ' + (bus.id + 1))) : ('BUS ' + (selBus + 1))}`);
      const grid = el('div', 'sg-chgrid');
      if (!channels.length) {
        grid.append(el('div', 'sg-empty', 'No channels — create channels (EDIT).'));
      }
      for (const ch of channels) {
        const assignedHere = ch.group === selBus;
        const inOther = ch.group != null && ch.group >= 0 && ch.group !== selBus;
        const c = el('button', 'sg-chip ch' + (assignedHere ? ' on' : ''),
                     (ch.name || `CH ${ch.id + 1}`) + (assignedHere ? ' ✓' : (inOther ? ' ↗' : '')));
        c.title = assignedHere ? 'In this subgroup (click — back to master)'
                               : 'Click to assign to this subgroup';
        c.addEventListener('click', async () => {
          err.textContent = '';
          try {
            // Клик по уже назначенному в эту группу — снять (в мастер, -1).
            const target = assignedHere ? -1 : selBus;
            await handlers.onAssign?.(ch.id, target);
            refresh();
          } catch (e) { err.textContent = e?.message || String(e); }
        });
        grid.append(c);
      }
      body.append(sec, grid);
    }
  };

  const onKey = e => { if (e.key === 'Escape') closeAll(); };
  const closeAll = () => { backdrop.remove(); document.removeEventListener('keydown', onKey); };
  closeBtn.addEventListener('click', closeAll);
  backdrop.addEventListener('pointerdown', e => { if (e.target === backdrop) closeAll(); });
  document.addEventListener('keydown', onKey);

  refresh();
  document.body.appendChild(backdrop);
  return { close: closeAll, refresh };
}
