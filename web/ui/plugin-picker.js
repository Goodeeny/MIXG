/* ==========================================================================
   MIX.G — диалог выбора плагина для слота.

   Открывается из EDIT → СЛОТn (пустой слот) или из меню слота («Заменить»).

   Решения:
     * два раздела — «Встроенные» (native-ядра, фиксированный UI) и
       «CLAP» (внешние, UI собирается конструктором);
     * поиск по имени/вендору — при большом числе плагинов без него никак;
     * Enter выбирает первый отфильтрованный результат;
     * Esc / клик мимо — закрыть без изменений;
     * ошибка движка показывается в диалоге, а не теряется в toast.

   API возвращает объект { plugins, natives }; на выбор отдаём
   { kind: 'native', type } либо { kind: 'clap', path, id }.
   ========================================================================== */

const el = (tag, cls, html) => {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  if (html != null) e.innerHTML = html;
  return e;
};

/** Список пунктов из ответа /api/plugins в едином виде. */
function normalize(catalog) {
  const items = [];
  for (const n of catalog?.natives || []) {
    items.push({
      kind: 'native', key: `native:${n.type}`,
      name: n.name, vendor: n.vendor || 'MIX.G',
      params: n.params, payload: { type: n.type }
    });
  }
  for (const p of catalog?.plugins || []) {
    items.push({
      kind: 'clap', key: `clap:${p.path}:${p.id}`,
      name: p.name, vendor: p.vendor || '',
      params: null, payload: { path: p.path, id: p.id }
    });
  }
  return items;
}

/**
 * Показать диалог.
 * @param {object} opts
 * @param {object} opts.catalog  ответ /api/plugins
 * @param {string} opts.slotLabel  подпись слота («Слот 3»)
 * @param {(sel: object) => Promise<void>|void} opts.onPick
 */
export function showPluginPicker({ catalog, slotLabel, onPick }) {
  const all = normalize(catalog);

  const backdrop = el('div', 'pk-backdrop');
  const dlg = el('div', 'pk-dialog');
  backdrop.appendChild(dlg);

  const head = el('div', 'pk-head');
  head.append(
    el('div', 'pk-title', `Выбрать плагин — ${slotLabel}`),
    el('div', 'pk-count', `${all.length} доступно`)
  );
  const closeBtn = el('button', 'pk-close', '×');
  head.appendChild(closeBtn);

  const search = el('input', 'pk-search');
  search.placeholder = 'Поиск по имени или производителю…';
  search.spellcheck = false;

  const body = el('div', 'pk-body');
  const err = el('div', 'pk-error');

  dlg.append(head, search, body, err);

  let filtered = all;
  let cursor = 0;

  const renderList = () => {
    body.innerHTML = '';
    if (!filtered.length) {
      body.appendChild(el('div', 'pk-empty', 'Ничего не найдено'));
      return;
    }
    // Разделы: сначала встроенные, затем CLAP.
    for (const kind of ['native', 'clap']) {
      const group = filtered.filter(x => x.kind === kind);
      if (!group.length) continue;
      body.appendChild(el('div', 'pk-section',
        kind === 'native' ? 'Встроенные' : 'CLAP (внешние)'));

      group.forEach(item => {
        const idx = filtered.indexOf(item);
        const row = el('button', 'pk-item' + (idx === cursor ? ' on' : ''));
        const left = el('div', 'pk-item-main');
        left.append(
          el('span', 'pk-item-name', item.name),
          el('span', 'pk-item-vendor', item.vendor)
        );
        row.append(left,
          el('span', 'pk-item-kind', kind === 'native'
            ? `${item.params ?? '?'} параметров`
            : 'UI-конструктор'));
        row.dataset.idx = String(idx);
        row.addEventListener('click', () => { cursor = idx; choose(); });
        row.addEventListener('pointerenter', () => {
          cursor = idx;
          body.querySelectorAll('.pk-item').forEach(r =>
            r.classList.toggle('on', r.dataset.idx === String(idx)));
        });
        body.appendChild(row);
      });
    }
  };

  const filter = () => {
    const q = search.value.trim().toLowerCase();
    filtered = q
      ? all.filter(x => (x.name + ' ' + x.vendor).toLowerCase().includes(q))
      : all;
    cursor = 0;
    err.textContent = '';
    renderList();
  };

  const close = () => {
    backdrop.remove();
    document.removeEventListener('keydown', onKey);
  };

  let busy = false;
  const choose = async () => {
    if (busy || !filtered.length) return;
    const sel = filtered[cursor];
    if (!sel) return;
    busy = true;
    err.textContent = '';
    try {
      await onPick({ kind: sel.kind, ...sel.payload, name: sel.name });
      close();
    } catch (e) {
      // Оставляем диалог открытым: пользователь видит причину и пробует ещё.
      err.textContent = e?.message || String(e);
      busy = false;
    }
  };

  const onKey = (e) => {
    if (e.key === 'Escape') { e.preventDefault(); close(); return; }
    if (e.key === 'Enter') { e.preventDefault(); choose(); return; }
    if (e.key === 'ArrowDown' || e.key === 'ArrowUp') {
      e.preventDefault();
      if (!filtered.length) return;
      cursor = (cursor + (e.key === 'ArrowDown' ? 1 : -1) + filtered.length) % filtered.length;
      renderList();
      body.querySelector('.pk-item.on')?.scrollIntoView({ block: 'nearest' });
    }
  };

  search.addEventListener('input', filter);
  closeBtn.addEventListener('click', close);
  backdrop.addEventListener('pointerdown', e => { if (e.target === backdrop) close(); });
  document.addEventListener('keydown', onKey);

  filter();
  document.body.appendChild(backdrop);
  search.focus();
}
