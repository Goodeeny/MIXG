/* ==========================================================================
   MIX.G — окно создания AUX / FX (общее для обоих).

   UX:
     [+ Создать AUX]  [AUX 1] [AUX 2] ...   ← кнопки созданных
     клик по кнопке существующего — откр. его в EDIT (для настройки слотов).

   Окно не знает про движок: getItems()/handlers — колбэки.
   ========================================================================== */

const el = (tag, cls, html) => {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  if (html != null) e.innerHTML = html;
  return e;
};

/**
 * @param {object} o
 * @param {'aux'|'fx'}  o.kind
 * @param {() => Array}  o.getItems  → [{id, name, color}]
 * @param {(n)=>boolean} o.canAdd
 * @param {object} o.handlers { onAdd(name), onOpen(id) }
 */
export function showBusPicker({ kind, getItems, canAdd = () => true, handlers = {} }) {
  const label = kind === 'aux' ? 'AUX' : 'FX';
  const backdrop = el('div', 'pk-backdrop');
  const dlg = el('div', 'pk-dialog sg-dialog');
  const head = el('div', 'pk-head');
  head.append(el('div', 'pk-title', kind === 'aux' ? 'Мониторные AUX' : 'FX-каналы'));
  const closeBtn = el('button', 'pk-close', '×');
  head.appendChild(closeBtn);
  const err = el('div', 'pk-error');
  const body = el('div', 'sg-body');
  dlg.append(head, body, err);
  backdrop.appendChild(dlg);

  const refresh = () => {
    const items = (getItems ? getItems() : []) || [];
    body.innerHTML = '';
    const top = el('div', 'sg-top');
    const addBtn = el('button', 'sg-btn primary', `+ Создать ${label}`);
    addBtn.disabled = !canAdd(items.length);
    addBtn.addEventListener('click', async () => {
      err.textContent = '';
      try {
        await handlers.onAdd?.(`${label} ${items.length + 1}`);
        refresh();
      } catch (e) { err.textContent = e?.message || String(e); }
    });
    top.append(addBtn);
    if (!items.length) top.append(el('span', 'sg-empty', `Пока нет — создайте первый ${label}.`));
    for (const it of items) {
      const b = el('button', 'sg-chip', it.name || `${label} ${it.id + 1}`);
      b.style.setProperty('--fc', `var(${it.color || '--a1'})`);
      b.title = 'Открыть в EDIT (настройка слотов)';
      b.addEventListener('click', () => { handlers.onOpen?.(it.id); closeAll(); });
      top.append(b);
    }
    body.append(top);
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
