/* ==========================================================================
   MIX.G — диалог выбора плагина для слота.

   Открывается из EDIT → СЛОТn (пустой слот) или из меню слота («Заменить»).

   Двухколоночный (как в профессиональных хостах):
     ЛЕВАЯ  — фильтры (AND между секциями, «Все» снимает фильтр):
                • ТИП плагина:   Нативные / CLAP (VST3/LV2 — в будущем)
                • КАТЕГОРИЯ:     Динамическая (Comp/Gate/Limiter/DeEsser),
                                 EQ, Delay, Reverb, Модуляция,
                                 Generator, Утилиты (метры, аналайзеры…)
                • ПРОИЗВОДИТЕЛЬ: MIX.G / LSP / Calf / Dragonfly / …
     ПРАВАЯ  — поиск + список плагинов (фильтр×поиск), Enter — выбрать,
                точник/палец — клик; Esc / клик мимо — закрыть.

   Категория и производитель для КАТАЛОГА /api/plugins (kind/type/vendor/name)
   определяются эвристикой (каталог пока не отдаёт их полями) — см.
   classify()/vendorOf(): если движок добавит category/manufacturer, они
   будут использоваться напрямую (приоритетнее эвристики).

   API возвращает объект { plugins, natives }; на выбор отдаём
   { kind: 'native', type } либо { kind: 'clap', path, id }.
   ========================================================================== */

const el = (tag, cls, html) => {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  if (html != null) e.innerHTML = html;
  return e;
};

/* ---------- Категории (тип обработки) ---------- */
// Порядок — как в диалоге: сначала частые обработки.
export const CATEGORIES = [
  ['dyn',   'Dynamics'],
  ['eq',    'EQ'],
  ['delay', 'Delay'],
  ['reverb','Reverb'],
  ['mod',   'Modulation'],
  ['amp',   'Amp/Cab'],
  ['gen',   'Generator'],
  ['util',  'Utilities'],
];

const CAT_TITLES = Object.fromEntries(CATEGORIES);

/* Подстроки имени/id/type → категория. Порядок проверки важен:
   более специфичные (reverb/delay/eq/gate) раньше общих (comp/dyn). */
function categoryOf(item) {
  // Если движок отдаёт категорию полем — берём её.
  const given = (item.category || item.cat || '').toLowerCase();
  if (given && CAT_TITLES[given]) return given;
  const hay = `${item.type || ''} ${item.id || ''} ${item.name || ''} ${item.vendor || ''}`.toLowerCase();
  const has = (re) => re.test(hay);
  if (has(/ampforge|bassg|amp_?sim|ampsim|svt|preamp|guitar_?amp|cabinet|\bamp\b/)) return 'amp';
  if (has(/reverb|room_builder|impulse_response|impulse_reverb|early_reflections|reflections/)) return 'reverb';
  if (has(/delay|echo|slap/)) return 'delay';
  if (has(/(^|[_ .])eq(8|16|32)?([^a-z]|$)|equaliz|graph_equal|para_equal|geq|filter/)) return 'eq';
  if (has(/generator|oscillator|noise_gen|noise_generator|\bgen\b|^gen$/)) return 'gen';
  if (has(/chorus|phaser|flanger|tremolo|vibrato|auto_pan|synth_chorus/)) return 'mod';
  if (has(/comp|gate|limit|de[-_ ]?ess|expander|clipper|dyn|dynamics|trigger|autogain|loud/)) return 'dyn';
  return 'util';
}

/* ---------- Производитель (вендор) ----------
   У нативных ядер vendor = MIX.G; LSP/Calf/Dragonfly — подбренды (по
   префиксу type). У CLAP берём vendor из каталога; «LSP CLAP» — это
   тот же LSP (плагины LSP в формате CLAP), нормируем к LSP, чтобы
   фильтр «Производитель» не дублировал одну и ту же фирму. */
function vendorOf(item) {
  if (item.kind === 'native') {
    const t = (item.type || '').toLowerCase();
    if (t.startsWith('lsp')) return 'LSP';
    if (t.startsWith('calf')) return 'Calf';
    if (t.startsWith('df')) return 'Dragonfly';
    return item.vendor || 'MIX.G';
  }
  const v = (item.vendor || '').trim();
  if (/^lsp(\s+clap)?$/i.test(v)) return 'LSP';
  return v || '—';
}

/* Список пунктов из ответа /api/plugins в едином виде. */
function normalize(catalog) {
  const items = [];
  for (const n of catalog?.natives || []) {
    items.push({
      kind: 'native', key: `native:${n.type}`,
      name: n.name, type: n.type, vendor: n.vendor || 'MIX.G',
      params: n.params, payload: { type: n.type }
    });
  }
  for (const p of catalog?.plugins || []) {
    items.push({
      kind: 'clap', key: `clap:${p.path}:${p.id}`,
      name: p.name, id: p.id, vendor: p.vendor || '',
      params: null, payload: { path: p.path, id: p.id }
    });
  }
  for (const it of items) {
    it.cat = categoryOf(it);
    it.maker = vendorOf(it);
  }
  return items;
}

/* ---------- Фильтр-секция (левая колонка) ---------- */
function mkFilterSection(title, entries, active, onPick) {
  const sec = el('div', 'pk-fsection');
  sec.appendChild(el('div', 'pk-fsection-title', title));
  const list = el('div', 'pk-flist');
  for (const [id, label] of entries) {
    const b = el('button', 'pk-fbtn' + (id === active ? ' on' : ''), label);
    b.dataset.val = id;
    b.addEventListener('click', () => onPick(id));
    list.appendChild(b);
  }
  sec.appendChild(list);
  return sec;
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

  // ---- шапка ----
  const head = el('div', 'pk-head');
  head.append(
    el('div', 'pk-title', `Choose plugin — ${slotLabel}`),
    el('div', 'pk-count', `${all.length} available`)
  );
  const closeBtn = el('button', 'pk-close', '×');
  head.appendChild(closeBtn);

  // ---- две колонки ----
  const main = el('div', 'pk-main');

  // Левая: фильтры.
  const left = el('div', 'pk-left');
  // Правая: поиск + список.
  const right = el('div', 'pk-right');
  const search = el('input', 'pk-search');
  search.placeholder = 'Search by name…';
  search.spellcheck = false;
  const body = el('div', 'pk-body');
  const err = el('div', 'pk-error');
  right.append(search, body, err);
  main.append(left, right);

  dlg.append(head, main);

  // ---- состояние фильтров ----
  const f = { kind: 'all', cat: 'all', maker: 'all' };
  let filtered = all;
  let cursor = 0;

  /* Варианты фильтров строим из каталога (kind-фиксированные, cat/maker — реальные). */
  const kindEntries = [['all', 'All'], ['native', 'Native'], ['clap', 'CLAP']];
  const catEntries = [['all', 'All'],
    ...CATEGORIES.filter(([id]) => all.some(x => x.cat === id))];
  const makers = [...new Set(all.map(x => x.maker))].sort((a, b) => a.localeCompare(b));
  const makerEntries = [['all', 'All'], ...makers.map(m => [m, m])];

  const renderFilters = () => {
    left.innerHTML = '';
    left.append(
      mkFilterSection('Type', kindEntries, f.kind, (id) => { f.kind = id; apply(); }),
      mkFilterSection('Category', catEntries, f.cat, (id) => { f.cat = id; apply(); }),
      mkFilterSection('Manufacturer', makerEntries, f.maker, (id) => { f.maker = id; apply(); })
    );
  };

  const matches = (x) => {
    if (f.kind !== 'all' && x.kind !== f.kind) return false;
    if (f.cat !== 'all' && x.cat !== f.cat) return false;
    if (f.maker !== 'all' && x.maker !== f.maker) return false;
    const q = search.value.trim().toLowerCase();
    if (q && !(x.name + ' ' + (x.vendor || '') + ' ' + (x.id || x.type || '')).toLowerCase().includes(q)) return false;
    return true;
  };

  const renderList = () => {
    body.innerHTML = '';
    if (!filtered.length) {
      body.appendChild(el('div', 'pk-empty', 'Nothing found'));
      return;
    }
    // Группировка по kind (Нативные / CLAP) — видимые заголовки.
    for (const kind of ['native', 'clap']) {
      const group = filtered.filter(x => x.kind === kind);
      if (!group.length) continue;
      body.appendChild(el('div', 'pk-section',
        kind === 'native' ? 'Built-in (MIX.G)' : 'CLAP (external)'));

      group.forEach(item => {
        const idx = filtered.indexOf(item);
        const row = el('button', 'pk-item' + (idx === cursor ? ' on' : ''));
        const leftCol = el('div', 'pk-item-main');
        leftCol.append(
          el('span', 'pk-item-name', item.name),
          el('span', 'pk-item-vendor', `${item.maker} · ${CAT_TITLES[item.cat] || ''}`)
        );
        row.append(leftCol,
          el('span', 'pk-item-kind', kind === 'native'
            ? `${item.params ?? '?'} params`
            : 'CLAP'));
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

  const apply = () => {
    filtered = all.filter(matches);
    cursor = 0;
    err.textContent = '';
    renderFilters();
    renderList();
  };

  const close = () => {
    backdrop.remove();
    document.removeEventListener('keydown', onKey);
  };

  let busy = false;
  const choose = async () => {
    if (busy || !filtered.length) return;
    const idx = cursor >= 0 && cursor < filtered.length ? cursor : 0;
    const sel = filtered[idx];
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

  search.addEventListener('input', apply);
  closeBtn.addEventListener('click', close);
  backdrop.addEventListener('pointerdown', e => { if (e.target === backdrop) close(); });
  document.addEventListener('keydown', onKey);

  apply();
  document.body.appendChild(backdrop);
  search.focus();
}
