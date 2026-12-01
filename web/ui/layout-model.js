/* ==========================================================================
   MIX.G — модель раскладки интерфейса.

   Одна модель для всех четырёх режимов (MIX/EDIT/AUX/FX) и для будущих
   UI внешних плагинов.

   ГЛАВНЫЙ ПРИНЦИП — ШАБЛОН + АВТОРАЗМНОЖЕНИЕ.
   Каналов может быть 24, завтра 25. Поэтому полоса не раскладывается вручную
   для каждого канала: задаётся ТЕМПЛЕЙТ полосы (набор и геометрия блоков),
   а движок размножает его по числу объектов в зоне.

   Структура экрана:
     Screen
       zones[]      — ЗОНЫ: «каналы», «subgroup», «AUX», «FX», «мастер».
                      Каждая зона знает, ОТКУДА брать объекты и где стоять.
       fixedBlocks[]— блоки вне шаблона (заголовки, кнопки режима, AUX-вкладки)
       stripTemplate— ТЕМПЛЕЙТ полосы: блоки относительно полосы

   Все блоки — те же виды, что в approved-референсе, поэтому вид не меняется:
   шаблон по умолчанию = макет A.

   Координаты — в клетках сетки (columns, rowHeight). Пиксели считаются
   при отрисовке, раскладка переносима между экранами.
   ========================================================================== */

/* ---------- Виды блоков (1:1 с компонентами референса) ---------- */
export const BLOCK_KINDS = {
  knob:   { label: 'Кноб',      component: 'knob',   minW: 2, minH: 4 },
  fader:  { label: 'Фейдер',    component: 'fader',  minW: 2, minH: 8 },
  meter:  { label: 'Метр',      component: 'meter',  minW: 1, minH: 8 },
  scale:  { label: 'Шкала dB',  component: 'scale',  minW: 2, minH: 8 },
  button: { label: 'Кнопка',    component: 'button', minW: 2, minH: 2 },
  toggle: { label: 'Тумблер',   component: 'toggle', minW: 3, minH: 2 },
  select: { label: 'Селект',    component: 'select', minW: 4, minH: 2 },
  led:    { label: 'Лампочка',  component: 'led',    minW: 1, minH: 1 },
  label:  { label: 'Подпись',   component: 'label',  minW: 2, minH: 1 },
  slider: { label: 'Слайдер',   component: 'slider', minW: 4, minH: 2 },
  panner: { label: 'Панорама',  component: 'panner', minW: 3, minH: 4 },
  name:   { label: 'Экран имени', component: 'name', minW: 4, minH: 2 },
  tabs:   { label: 'Вкладки',   component: 'tabs',   minW: 6, minH: 2 }
};

/* ---------- Значения по умолчанию для новых блоков ---------- */
export const KIND_DEFAULTS = {
  knob:   { w: 2, h: 4, props: { min: 0, max: 1, def: 0.5 } },
  fader:  { w: 2, h: 9, props: { min: -60, max: 10, def: 0 } },
  meter:  { w: 1, h: 9, props: {} },
  scale:  { w: 2, h: 9, props: {} },
  button: { w: 2, h: 2, props: { text: 'SOLO', style: 'solo' } },
  toggle: { w: 3, h: 2, props: { text: 'Тумблер' } },
  select: { w: 4, h: 2, props: { options: ['—', 'Вариант'] } },
  led:    { w: 1, h: 1, props: {} },
  label:  { w: 2, h: 1, props: { text: 'Подпись' } },
  slider: { w: 5, h: 2, props: { min: -60, max: 6, def: -12 } },
  panner: { w: 3, h: 5, props: {} },
  name:   { w: 5, h: 2, props: {} },
  tabs:   { w: 8, h: 2, props: {} }
};

/* ---------- Акцентные цвета (палитра референса) ---------- */
export const ACCENTS = ['--a1','--a2','--a3','--a4','--a5','--a6','--a7','--a8'];

/* ---------- Типы объектов, из которых размножаются полосы ---------- */
export const ZONE_KINDS = {
  channels: { label: 'Каналы',  colors: 'per-channel' },
  subgroup: { label: 'Сабгруппы', colors: 'per-channel' },
  aux:      { label: 'AUX',     colors: 'per-channel' },
  fx:       { label: 'FX',      colors: 'per-channel' },
  master:   { label: 'Мастер',  colors: 'fixed' }
};

let nextId = 1;
export const newId = (kind) => `${kind}_${nextId++}`;

/* ==========================================================================
   Блоки
   ========================================================================== */

/**
 * @param kind  вид блока
 * @param over  переопределения; x/y/w/h в клетках шаблона
 */
export function makeBlock(kind, over = {}) {
  const def = KIND_DEFAULTS[kind] || { w: 2, h: 2, props: {} };
  return {
    id: newId(kind),
    kind,
    x: over.x ?? 0,
    y: over.y ?? 0,
    w: over.w ?? def.w,
    h: over.h ?? def.h,
    color: over.color ?? '--a1',
    bind: over.bind ?? null,     // { target, param }
    props: Object.assign({}, def.props, over.props || {})
  };
}

export function clampBlock(screen, b) {
  const k = BLOCK_KINDS[b.kind] || { minW: 1, minH: 1 };
  b.w = Math.max(k.minW, b.w);
  b.h = Math.max(k.minH, b.h);
  b.x = Math.max(0, b.x);
  b.y = Math.max(0, b.y);
  return b;
}

/* ==========================================================================
   Шаблон полосы и зоны
   ========================================================================== */

/** Шаблон полосы = блоки, у которых координаты внутри полосы. */
export function makeStripTemplate(blocks = [], over = {}) {
  return { id: newId('template'), w: over.w ?? 6, h: over.h ?? 14, blocks };
}

/** Зона экрана: откуда брать объекты и где стоят полосы. */
export function makeZone(kind, over = {}) {
  return {
    id: newId('zone'),
    kind,                        // channels | subgroup | aux | fx | master
    x: over.x ?? 0,              // клетка сетки
    y: over.y ?? 0,
    maxWidth: over.maxWidth ?? 0 // 0 = без ограничения (растягивать)
  };
}

/* ==========================================================================
   Экран
   ========================================================================== */

export const MODE_ORDER = ['mix', 'edit', 'aux', 'fx'];
export const MODE_LABELS = { mix: 'MIX', edit: 'EDIT', aux: 'AUX', fx: 'FX' };

export function makeScreen(mode, opts = {}) {
  return {
    id: `screen_${mode}`,
    mode,
    columns: opts.columns ?? 24,
    rowHeight: opts.rowHeight ?? 22,
    gap: opts.gap ?? 4,
    zones: opts.zones ?? [],
    fixedBlocks: opts.fixedBlocks ?? [],
    stripTemplate: opts.stripTemplate ?? makeStripTemplate(),
    auxTabs: opts.auxTabs ?? [],      // для AUX/FX: имена вкладок
    selectedTab: opts.selectedTab ?? 0
  };
}

export function makeLayout(screens) {
  return {
    version: 1,
    screens: screens ?? MODE_ORDER.map(m => makeScreen(m)),
    activeMode: 'mix'
  };
}

/* ==========================================================================
   Геометрия отрисовки
   ========================================================================== */

/** Строка сетки шаблона в пикселях (радиус одного шага). */
export const gridX = (screen) => 24;     // ширина клетки: 6 клеток = 144px (как полоса референса)
export const gridY = (screen) => screen.rowHeight + screen.gap;

/** Прямоугольник блока в CSS (пиксели), относительно контейнера полосы. */
export function blockStyle(screen, b) {
  return {
    left:   `${b.x * gridX(screen)}px`,
    top:    `${b.y * gridY(screen)}px`,
    width:  `${b.w * gridX(screen)}px`,
    height: `${b.h * gridY(screen)}px`
  };
}

/* ==========================================================================
   Проверки
   ========================================================================== */

/** Какие параметры имеет смысл привязывать к данному виду блока. */
export const BINDABLE = {
  knob:   ['faderDb', 'pan', 'trimDb', 'send'],
  fader:  ['faderDb'],
  meter:  ['meter'],
  scale:  [],
  led:    ['clip'],
  button: ['mute', 'solo', 'mainOn', 'bypass'],
  toggle: ['mute', 'solo', 'mainOn', 'phase', 'bypass'],
  slider: ['faderDb', 'send'],
  select: [],
  label:  [],
  panner: ['pan'],
  name:   [],
  tabs:   []
};

export function describeBind(bind) {
  if (!bind) return '— не привязан —';
  return bind.param;
}

/** Предупреждения, из-за которых блок ничего не делает. */
export function blockProblems(b) {
  if (b.kind === 'label' || b.kind === 'scale' || b.kind === 'name' || b.kind === 'tabs')
    return [];
  const allowed = BINDABLE[b.kind] || [];
  const out = [];
  if (!b.bind) {
    if (b.kind === 'meter' || b.kind === 'led') out.push('индикатор без источника');
    else if (allowed.length) out.push('не привязан к параметру');
    return out;
  }
  if (allowed.length && !allowed.includes(b.bind.param))
    out.push(`«${BLOCK_KINDS[b.kind]?.label}» не умеет «${b.bind.param}»`);
  return out;
}

/* ==========================================================================
   Стандартные экраны (по умолчанию = макет A)
   ========================================================================== */

/**
 * Шаблон полосы из референса, сверху вниз: панорама → клип →
 * [метр · шкала · фейдер] → MUTE → экран имени.
 * Клетка: 10px × (22+4)px. Ширина полосы 6 клеток = 60px внешне,
 * внутренний контент 144px при отрисовке (см. gridX).
 */
export function defaultStripTemplate() {
  return makeStripTemplate([
    // Панорама: 72px кноб + шкала L/C/R + значение (≈4 клетки).
    makeBlock('panner', { x: 0, y: 0,  w: 6, h: 4, bind: { target: 'channel', param: 'pan' } }),
    // Клип-лампочка над метром (y=4, одна клетка).
    makeBlock('led',    { x: 0, y: 4,  w: 1, h: 1, bind: { target: 'channel', param: 'clip' } }),
    // Тело: метр 24 · шкала 48 · фейдер 48 = 5 клеток.
    makeBlock('meter',  { x: 0, y: 5,  w: 1, h: 10, bind: { target: 'channel', param: 'meter' } }),
    makeBlock('scale',  { x: 1, y: 5,  w: 2, h: 10 }),
    makeBlock('fader',  { x: 3, y: 5,  w: 2, h: 10, bind: { target: 'channel', param: 'faderDb' } }),
    makeBlock('button', { x: 0, y: 15, w: 6, h: 2, props: { text: 'MUTE', style: 'mute' },
                          bind: { target: 'channel', param: 'mute' } }),
    makeBlock('name',   { x: 0, y: 17, w: 6, h: 2 })
  ], { w: 6, h: 19 });
}

export function defaultScreens() {
  return [
    makeScreen('mix', {
      zones: [
        makeZone('channels', { x: 0,  y: 0 }),
        makeZone('subgroup', { x: 16, y: 0 }),
        makeZone('aux',      { x: 19, y: 0 }),
        makeZone('fx',       { x: 21, y: 0 }),
        makeZone('master',   { x: 23, y: 0 })
      ],
      stripTemplate: defaultStripTemplate()
    }),
    makeScreen('edit', {
      zones: [makeZone('master', { x: 0, y: 0 })],
      stripTemplate: defaultStripTemplate()
    }),
    makeScreen('aux', {
      stripTemplate: defaultStripTemplate(),
      auxTabs: ['AUX 1', 'AUX 2', 'AUX 3', 'AUX 4']
    }),
    makeScreen('fx', {
      stripTemplate: defaultStripTemplate(),
      auxTabs: ['FX 1', 'FX 2', 'FX 3', 'FX 4']
    })
  ];
}

/* ==========================================================================
   Сериализация: файл раскладки
   ========================================================================== */

export function exportLayout(layout) {
  return JSON.stringify({
    version: 1,
    activeMode: layout.activeMode,
    screens: layout.screens
  }, null, 2);
}

export function importLayout(text) {
  const data = JSON.parse(text);
  if (!data || !Array.isArray(data.screens) || !data.screens.length)
    throw new Error('файл не похож на раскладку MIX.G');

  // Поднять счётчик id, чтобы новые блоки не конфликтовали со старыми.
  const bump = (id) => {
    const m = /_(\d+)$/.exec(id || '');
    if (m) nextId = Math.max(nextId, Number(m[1]) + 1);
  };
  data.screens.forEach(s => {
    (s.fixedBlocks || []).forEach(b => bump(b.id));
    (s.stripTemplate?.blocks || []).forEach(b => bump(b.id));
    (s.zones || []).forEach(z => bump(z.id));
  });

  return {
    version: 1,
    activeMode: data.activeMode || 'mix',
    screens: data.screens.map(s => Object.assign(makeScreen(s.mode || 'mix'), s))
  };
}
