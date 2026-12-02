/* ==========================================================================
   MIX.G — окно «Сабгруппы».

   Открывается кнопкой «САБГРУППЫ» в верхней строке и показывает список
   шин-сабгрупп: добавить, переименовать, удалить последнюю, назначить выход.

   Отдельное окно, а не режим: сабгрупп обычно немного, и они настраиваются
   редко — держать под них целый экран MIX не оправдано.

   Окно не знает про движок: state приходит снимком, действия — колбэками.
   ========================================================================== */

const el = (tag, cls, html) => {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  if (html != null) e.innerHTML = html;
  return e;
};

/**
 * @param {object} opts
 * @param {Array}  opts.buses    [{id, name, value, toMaster, color}]
 * @param {boolean} opts.canAdd  есть ли место (kMaxBuses)
 * @param {object} opts.handlers { onAdd(name), onRename(id,name),
 *                                onRemove(id), onSelect(id) }
 */
export function showSubgroups({ buses = [], canAdd = true, handlers = {} } = {}) {
  const backdrop = el('div', 'pk-backdrop');
  const dlg = el('div', 'pk-dialog sg-dialog');

  const head = el('div', 'pk-head');
  head.append(el('div', 'pk-title', 'Сабгруппы'));
  const closeBtn = el('button', 'pk-close', '×');
  head.appendChild(closeBtn);

  const err = el('div', 'pk-error');

  // ---- добавление новой сабгруппы ----
  const addRow = el('div', 'sg-add');
  const addName = el('input', 'sg-input');
  addName.placeholder = 'Имя новой сабгруппы';
  addName.value = `BUS ${buses.length + 1}`;
  addName.spellcheck = false;
  const addBtn = el('button', 'sg-btn primary', '+ Создать');
  addBtn.disabled = !canAdd;
  const doAdd = async () => {
    const name = addName.value.trim() || `BUS ${buses.length + 1}`;
    try {
      await handlers.onAdd?.(name);
      closeAll();
    } catch (e) { err.textContent = e?.message || String(e); }
  };
  addBtn.addEventListener('click', doAdd);
  addName.addEventListener('keydown', e => { if (e.key === 'Enter') doAdd(); });
  addRow.append(addName, addBtn);

  // ---- список существующих ----
  const list = el('div', 'sg-list');
  if (!buses.length) {
    list.appendChild(el('div', 'sg-empty', 'Сабгрупп пока нет — создайте первую.'));
  }
  const lastId = buses.length ? buses[buses.length - 1].id : null;

  buses.forEach(bus => {
    const row = el('div', 'sg-row');
    row.style.setProperty('--fc', `var(${bus.color || '--a1'})`);

    const name = el('input', 'sg-name');
    name.value = bus.name || `BUS ${bus.id + 1}`;
    name.spellcheck = false;
    name.addEventListener('change', async () => {
      const v = name.value.trim();
      if (!v) { name.value = bus.name; return; }
      try { await handlers.onRename?.(bus.id, v); }
      catch (e) { err.textContent = e?.message || String(e); }
    });

    const acts = el('div', 'sg-acts');
    const openBtn = el('button', 'sg-btn', 'Изменить');
    openBtn.addEventListener('click', () => { handlers.onSelect?.(bus.id); closeAll(); });

    const del = el('button', 'sg-btn danger', 'Удалить');
    let armed = false;
    del.addEventListener('click', async () => {
      // Удалять можно только последнюю: ссылки на индексы не сдвигаются.
      if (bus.id !== lastId) { err.textContent = 'Удалять можно только последнюю сабгруппу'; return; }
      if (!armed) {
        armed = true; del.textContent = 'Точно?';
        setTimeout(() => { if (del.isConnected) { armed = false; del.textContent = 'Удалить'; } }, 3000);
        return;
      }
      try { await handlers.onRemove?.(bus.id); closeAll(); }
      catch (e) { err.textContent = e?.message || String(e); }
    });

    acts.append(openBtn, del);
    row.append(name, acts);
    list.appendChild(row);
  });

  dlg.append(
    head,
    el('div', 'sg-section', 'Создать'),
    addRow,
    el('div', 'sg-section', 'Существующие'),
    list,
    err,
    el('div', 'sg-foot')
  );
  backdrop.appendChild(dlg);

  const onKey = e => { if (e.key === 'Escape') closeAll(); };
  const closeAll = () => { backdrop.remove(); document.removeEventListener('keydown', onKey); };
  closeBtn.addEventListener('click', closeAll);
  backdrop.addEventListener('pointerdown', e => { if (e.target === backdrop) closeAll(); });
  document.addEventListener('keydown', onKey);

  document.body.appendChild(backdrop);
  return { close: closeAll };
}
