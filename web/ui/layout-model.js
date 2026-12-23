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

/* Версия КОДОВЫХ шаблонов. Повышайте при изменении геометрии шаблонов
   (channel/subgroup/aux/fx/master): сохранённые сессии со старой версией
   получат новые шаблоны из кода, а пользовательские зоны/правки сохранятся. */
export const TEMPLATES_REV = 23;
export const BLOCK_KINDS = {
  knob:   { label: 'Knob',      component: 'knob',   minW: 2, minH: 4 },
  fader:  { label: 'Fader',    component: 'fader',  minW: 2, minH: 8 },
  meter:  { label: 'Meter',      component: 'meter',  minW: 1, minH: 8 },
  scale:  { label: 'dB scale',  component: 'scale',  minW: 2, minH: 8 },
  button: { label: 'Button',    component: 'button', minW: 2, minH: 2 },
  toggle: { label: 'Toggle',   component: 'toggle', minW: 3, minH: 2 },
  select: { label: 'Select',    component: 'select', minW: 4, minH: 2 },
  led:    { label: 'LED',  component: 'led',    minW: 1, minH: 1 },
  label:  { label: 'Label',   component: 'label',  minW: 2, minH: 1 },
  slider: { label: 'Slider',   component: 'slider', minW: 4, minH: 2 },
  panner: { label: 'Panner',  component: 'panner', minW: 3, minH: 4 },
  name:   { label: 'Name display', component: 'name', minW: 4, minH: 2 },
  tabs:   { label: 'Tabs',   component: 'tabs',   minW: 6, minH: 2 },
  panel:    { label: 'Panel',      component: 'panel',    minW: 3, minH: 3 },
  divider:  { label: 'Divider', component: 'divider',  minW: 1, minH: 1 }
};

/* ---------- Значения по умолчанию для новых блоков ---------- */
export const KIND_DEFAULTS = {
  knob:   { w: 2, h: 4, props: { min: 0, max: 1, def: 0.5 } },
  fader:  { w: 2, h: 9, props: { min: -60, max: 10, def: 0 } },
  meter:  { w: 1, h: 9, props: {} },
  scale:  { w: 2, h: 9, props: {} },
  button: { w: 2, h: 2, props: { text: 'SOLO', style: 'solo' } },
  toggle: { w: 3, h: 2, props: { text: 'Toggle' } },
  select: { w: 4, h: 2, props: { options: ['—', 'Option'] } },
  led:    { w: 1, h: 1, props: {} },
  label:  { w: 2, h: 1, props: { text: 'Label' } },
  slider: { w: 5, h: 2, props: { min: -60, max: 6, def: -12 } },
  panner: { w: 3, h: 5, props: {} },
  name:   { w: 5, h: 2, props: {} },
  tabs:   { w: 8, h: 2, props: {} },
  panel:   { w: 10, h: 8, props: { radius: 8, fill: 'soft' } },
  divider: { w: 6, h: 1, props: { orient: 'h' } }
};

/* ---------- Акцентные цвета (палитра референса) ---------- */
export const ACCENTS = ['--a1','--a2','--a3','--a4','--a5','--a6','--a7','--a8'];

/* ---------- Типы объектов, из которых размножаются полосы ---------- */
export const ZONE_KINDS = {
  channels: { label: 'Channels',  colors: 'per-channel' },
  subgroup: { label: 'Subgroups', colors: 'per-channel' },
  aux:      { label: 'AUX',     colors: 'per-channel' },
  fx:       { label: 'FX',      colors: 'per-channel' },
  master:   { label: 'Master',  colors: 'fixed' }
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
    // Адаптив по высоте: блок, прижатый к низу полосы (MUTE/имя).
    anchor: over.anchor || null, // 'bottom' | null
    offset: over.offset ?? 0,    // отступ от низа в клетках (при anchor)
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

/**
 * Эффективная геометрия полосы: раскрывает адаптив по высоте.
 *
 * Адаптив (без mutации модели):
 *   • блоки с props.body === true (метр/шкала/фейдер) ТЯНУТСЯ: их высота =
 *     от y до верха группы «прижатых к низу» (anchor:'bottom');
 *   • блоки с anchor:'bottom' (MUTE/имя) отсчитываются ОТ НИЗА: y = h − hBlock − offset.
 *   • tpl.h — фактическая высота (задаётся при рендере под 10/12).
 */
export function resolveStrip(tpl, HOverride) {
  if (!tpl || !Array.isArray(tpl.blocks)) return [];
  // H можно переопределить (например, стрип без блока имени — на 2.8u короче).
  const H = (HOverride != null) ? HOverride : tpl.h;
  // Хвосты: прижатые к низу, отсортированы снизу вверх по offset.
  const tails = tpl.blocks.filter(b => b.anchor === 'bottom');
  // Сколько места занимают хвосты (максимум: самый высокий от низа).
  let tailTop = H;
  for (const b of tails) {
    const off = b.offset ?? 0;
    b._y = Math.max(0, H - off - b.h);
    tailTop = Math.min(tailTop, b._y);
  }
  return tpl.blocks.map(b => {
    const y = b.anchor === 'bottom' ? b._y : b.y;
    let h = b.h;
    if (b.props && b.props.body) h = Math.max(1, tailTop - y);   // тянем тело до хвостов
    return { b, y, h };
  });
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
  const templates = opts.templates || defaultTemplates();
  return {
    id: `screen_${mode}`,
    mode,
    columns: opts.columns ?? 24,
    rowHeight: opts.rowHeight ?? 22,
    gap: opts.gap ?? 4,
    zones: opts.zones ?? [],
    fixedBlocks: opts.fixedBlocks ?? [],
    // ОТДЕЛЬНЫЙ ШАБЛОН НА КАЖДУЮ ЗОНУ: каналы, сабгруппы, AUX, FX, мастер
    // раскладываются независимо (мастер короче, у FX своя комплектация).
    templates,
    auxTabs: opts.auxTabs ?? [],      // для AUX/FX: имена вкладок
    selectedTab: opts.selectedTab ?? 0,
    editSlots: opts.editSlots ?? 8,   // вкладок СЛОТn в EDIT
    editActiveTab: opts.editActiveTab ?? 0
  };
}

/** Шаблон конкретной зоны экрана. */
export function templateFor(screen, zoneKind) {
  return screen.templates?.[zoneKind] || screen.templates?.channels;
}

export function makeLayout(screens) {
  return {
    version: 1,
    screens: screens ?? MODE_ORDER.map(m => makeScreen(m)),
    activeMode: 'mix'
  };
}

/* ==========================================================================
   Геометрия отрисовки — ЕДИНАЯ ЕДИНИЦА u
   ==========================================================================
   Мир состоит из квадратов-единиц u (CSS px). u = min(W/72, H/36):
     • W/72 — ширина на 72 единицы (12 стрипов по 6u);
     • H/36 — высота на 36 единиц.
   Берём МЕНЬШЕЕ — поэтому макет целиком виден на любом экране
   (1024×768…1920×1080, iPad), без обрезки, и не искажается.

   Всё в модели — в единицах u (x/y/w/h — целые «клетки»=u);
   в пиксели переводится только на отрисовке. Шрифты/отступы в CSS
   тоже считаются от var(--u), которую выставляет applyU().
   ========================================================================== */

const U_MIN = 8;      // нижний порог: мельче — нечитаемо
const U_MAX = 48;     // верхний порог: на огромных экранах не раздуваем

export function computeU(w = window.innerWidth, h = window.innerHeight) {
  const u = Math.min(w / 72, h / 36);
  return Math.max(U_MIN, Math.min(U_MAX, u));
}

let _u = computeU();

/** Текущая единица u в px. */
export const getU = () => _u;

/** Пересчитать u (на старте и при resize/повороте) и раздать в CSS. */
/* Профиль касания: 'auto' | 'on' | 'off'. Хранится в localStorage. */
const TOUCH_KEY = 'mixg.touch';
let _touchMode = (() => {
  try { return localStorage.getItem(TOUCH_KEY) || 'auto'; } catch { return 'auto'; }
})();
if (_touchMode !== 'auto' && _touchMode !== 'on' && _touchMode !== 'off') _touchMode = 'auto';

export const getTouchMode = () => _touchMode;
/** Установить профиль ('auto'|'on'|'off'), сохранить и переприменить. */
export function setTouchMode(mode) {
  _touchMode = (mode === 'on' || mode === 'off') ? mode : 'auto';
  try { localStorage.setItem(TOUCH_KEY, _touchMode); } catch { /* ignore */ }
  applyU();
  return _touchMode;
}

/** Нужен ли большой touch-профиль при текущей ширине/указателе. */
function wantTouch() {
  if (_touchMode === 'on') return true;
  if (_touchMode === 'off') return false;
  let coarse = false;
  try { coarse = matchMedia('(pointer: coarse)').matches; } catch { /* нет matchMedia */ }
  return coarse || window.innerWidth <= 1300 || window.innerHeight <= 820;
}

export function applyU() {
  _u = computeU();
  const r = document.documentElement;
  r.style.setProperty('--u', _u + 'px');
  // Сенсор/узкий экран или принудительно (Settings → THEME) → touch-профиль.
  r.classList.toggle('touch', wantTouch());
  // Базовая типографика — за u, но не мельче 12px (10" планшет: читаемость).
  const fs = Math.max(12, _u * 0.52);
  r.style.setProperty('--fs', fs + 'px');
  // --tap: минимальный размер пальцевой зоны (44px — стандарт; чуть больше с u).
  r.style.setProperty('--tap', Math.max(44, _u * 2.4) + 'px');
  return _u;
}

/** Клетка сетки: и по X, и по Y = u (квадрат, ручки не искажаются). */
export const gridX = () => _u;
export const gridY = () => _u;

/** Прямоугольник блока в CSS-пикселях, относительно контейнера полосы. */
export function blockStyle(screen, b) {
  return {
    left:   `${b.x * _u}px`,
    top:    `${b.y * _u}px`,
    width:  `${b.w * _u}px`,
    height: `${b.h * _u}px`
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
  tabs:   [],
  panel:  [],
  divider: []
};

export function describeBind(bind) {
  if (!bind) return '— unbound —';
  return bind.param;
}

/** Предупреждения, из-за которых блок ничего не делает. */
export function blockProblems(b) {
  if (b.kind === 'label' || b.kind === 'scale' || b.kind === 'name' ||
      b.kind === 'tabs' || b.kind === 'panel' || b.kind === 'divider')
    return [];
  const allowed = BINDABLE[b.kind] || [];
  const out = [];
  if (!b.bind) {
    if (b.kind === 'meter' || b.kind === 'led') out.push('indicator without source');
    else if (allowed.length) out.push('not bound to a parameter');
    return out;
  }
  if (allowed.length && !allowed.includes(b.bind.param))
    out.push(`«${BLOCK_KINDS[b.kind]?.label}» cannot bind «${b.bind.param}»`);
  return out;
}

/* ==========================================================================
   Стандартные экраны (по умолчанию = макет A)
   ========================================================================== */

/* ==========================================================================
   Пять шаблонов — по одному на каждую зону
   ========================================================================== */

/**
 * Общая часть полосы (адаптив по высоте):
 *   y=0..3  панорама (h=4)
 *   y=4     клип-LED
 *   y=5..   тело (props.body=true) — ТЯНЕТСЯ до хвостов снизу
 * Максимальная высота шаблона — STRIP_ROWS (30u = 10/12 H при u=H/36).
 */
const STRIP_ROWS = 40;   // ~39.3u: пропорции референса Mix1.svg

function stripHeadAndBody(withPan = true, stereoMeter = false) {
  const out = [];
  let y = 0;
  if (withPan) {
    out.push(makeBlock('panner', { x: 0, y, w: 6, h: 4,
                                   bind: { target: 'channel', param: 'pan' } }));
    y += 4;
  }
  out.push(makeBlock('led', { x: 0, y, w: 1, h: 1, bind: { target: 'channel', param: 'clip' } }));
  const bodyY = y + 1;
  const bodyH = 12;   // минимум; раскрывается до хвостов (props.body)
  if (stereoMeter) {
    out.push(makeBlock('meter', { x: 0, y: bodyY, w: 1, h: bodyH, props: { chan: 'L', body: true },
                                  bind: { target: 'bus', param: 'meter' } }));
    out.push(makeBlock('meter', { x: 1, y: bodyY, w: 1, h: bodyH, props: { chan: 'R', body: true },
                                  bind: { target: 'bus', param: 'meter' } }));
    out.push(makeBlock('scale', { x: 2, y: bodyY, w: 1, h: bodyH, props: { body: true } }));
    out.push(makeBlock('fader', { x: 3, y: bodyY, w: 3, h: bodyH, props: { body: true },
                                  bind: { target: 'channel', param: 'faderDb' } }));
  } else {
    out.push(makeBlock('meter', { x: 0, y: bodyY, w: 1, h: bodyH, props: { body: true },
                                  bind: { target: 'channel', param: 'meter' } }));
    out.push(makeBlock('scale', { x: 1, y: bodyY, w: 2, h: bodyH, props: { body: true } }));
    out.push(makeBlock('fader', { x: 3, y: bodyY, w: 2, h: bodyH, props: { body: true },
                                  bind: { target: 'channel', param: 'faderDb' } }));
  }
  return { blocks: out, bodyTop: bodyY };
}

/** Шаблон КАНАЛА — 1:1 по референсу Mix1.svg (6×40u):
 *   PAN (кноб + L/R)  y0..4.8
 *   SOLO  x1.3 w3.6  y4.8 h1.5
 *   CLIP  x1.3 w0.7  y7.8
 *   METR  L/R (x1.2/1.75 w0.34) — как у шин (моно-канал: L≈R в движке)
 *   ФЕЙДЕР x3.0 w2.6 (тело, плашка)
 *   MUTE  x1.24 w3.6  снизу  +  ИМЯ (h3.4) снизу
 */
export function channelTemplate() {
  const out = [
    makeBlock('panner', { x: 0, y: 0, w: 6, h: 4.8,
                          bind: { target: 'channel', param: 'pan' } }),
    makeBlock('button', { x: 1.3, y: 4.8, w: 3.6, h: 1.5,
      props: { text: 'SOLO', style: 'solo' },
      bind: { target: 'channel', param: 'solo' } }),
    makeBlock('led', { x: 1.1, y: 7.6, w: 2.6, h: 0.9, bind: { target: 'channel', param: 'clip' } }),
    makeBlock('meter', { x: 1.2, y: 8.8, w: 0.34, h: 20, props: { fill: true, chan: 'L', body: true, stereoPair: true },
                         bind: { target: 'channel', param: 'meter' } }),
    makeBlock('meter', { x: 1.75, y: 8.8, w: 0.34, h: 20, props: { fill: true, chan: 'R', body: true, stereoOnly: true },
                         bind: { target: 'channel', param: 'meter' } }),
    makeBlock('scale', { x: 2.15, y: 8.8, w: 0.85, h: 20, props: { body: true } }),
    makeBlock('fader', { x: 3.0, y: 8.8, w: 2.6, h: 20, props: { body: true },
                         bind: { target: 'channel', param: 'faderDb' } }),
    makeBlock('button', { x: 1.24, y: 0, w: 3.62, h: 1.6, offset: 2.8, anchor: 'bottom',
      props: { text: 'MUTE', style: 'mute' },
      bind: { target: 'channel', param: 'mute' } }),
    makeBlock('name', { x: 0, y: 0, w: 6, h: 2.8, offset: 0, anchor: 'bottom' })
  ];
  return makeStripTemplate(out, { w: 6, h: STRIP_ROWS });
}

/** Шаблон САБГРУППЫ — стерео-метр (L/R), остальное как канал. */
export function subgroupTemplate() {
  const out = [
    makeBlock('panner', { x: 0, y: 0, w: 6, h: 4.8,
                          bind: { target: 'bus', param: 'pan' } }),
    makeBlock('button', { x: 1.3, y: 4.8, w: 3.6, h: 1.5,
      props: { text: 'SOLO', style: 'solo' }, bind: { target: 'bus', param: 'solo' } }),
    makeBlock('led', { x: 1.1, y: 7.6, w: 2.6, h: 0.9, bind: { target: 'bus', param: 'clip' } }),
    makeBlock('meter', { x: 1.2, y: 8.8, w: 0.34, h: 20, props: { fill: true, chan: 'L', body: true },
                         bind: { target: 'bus', param: 'meter' } }),
    makeBlock('meter', { x: 1.75, y: 8.8, w: 0.34, h: 20, props: { fill: true, chan: 'R', body: true },
                         bind: { target: 'bus', param: 'meter' } }),
    makeBlock('scale', { x: 2.15, y: 8.8, w: 0.85, h: 20, props: { body: true } }),
    makeBlock('fader', { x: 3.0, y: 8.8, w: 2.6, h: 20, props: { body: true },
                         bind: { target: 'bus', param: 'faderDb' } }),
    makeBlock('button', { x: 1.24, y: 0, w: 3.62, h: 1.6, offset: 2.8, anchor: 'bottom',
      props: { text: 'MUTE', style: 'mute' }, bind: { target: 'bus', param: 'mute' } }),
    makeBlock('name', { x: 0, y: 0, w: 6, h: 2.8, offset: 0, anchor: 'bottom' })
  ];
  return makeStripTemplate(out, { w: 6, h: STRIP_ROWS });
}

/** Шаблон AUX — стерео-метр, без SOLO (как в референсе нет SOLO у AUX). */
export function auxTemplate() {
  const out = [
    makeBlock('panner', { x: 0, y: 0, w: 6, h: 4.8,
                          bind: { target: 'aux', param: 'pan' } }),
    makeBlock('led', { x: 1.1, y: 7.6, w: 2.6, h: 0.9, bind: { target: 'aux', param: 'clip' } }),
    makeBlock('meter', { x: 1.2, y: 8.8, w: 0.34, h: 20, props: { fill: true, chan: 'L', body: true },
                         bind: { target: 'aux', param: 'meter' } }),
    makeBlock('meter', { x: 1.75, y: 8.8, w: 0.34, h: 20, props: { fill: true, chan: 'R', body: true },
                         bind: { target: 'aux', param: 'meter' } }),
    makeBlock('scale', { x: 2.15, y: 8.8, w: 0.85, h: 20, props: { body: true } }),
    makeBlock('fader', { x: 3.0, y: 8.8, w: 2.6, h: 20, props: { body: true },
                         bind: { target: 'aux', param: 'faderDb' } }),
    makeBlock('button', { x: 1.24, y: 0, w: 3.62, h: 1.6, offset: 2.8, anchor: 'bottom',
                          props: { text: 'MUTE', style: 'mute' },
                          bind: { target: 'aux', param: 'mute' } }),
    makeBlock('name', { x: 0, y: 0, w: 6, h: 2.8, offset: 0, anchor: 'bottom' })
  ];
  return makeStripTemplate(out, { w: 6, h: STRIP_ROWS });
}

/** Шаблон FX — стерео-метр (L/R), SOLO центр. */
export function fxTemplate() {
  const out = [
    makeBlock('panner', { x: 0, y: 0, w: 6, h: 4.8,
                          bind: { target: 'fx', param: 'pan' } }),
    makeBlock('button', { x: 1.3, y: 4.8, w: 3.6, h: 1.5,
      props: { text: 'SOLO', style: 'solo' }, bind: { target: 'fx', param: 'solo' } }),
    makeBlock('led', { x: 1.1, y: 7.6, w: 2.6, h: 0.9, bind: { target: 'fx', param: 'clip' } }),
    makeBlock('meter', { x: 1.2, y: 8.8, w: 0.34, h: 20, props: { fill: true, chan: 'L', body: true },
                         bind: { target: 'fx', param: 'meter' } }),
    makeBlock('meter', { x: 1.75, y: 8.8, w: 0.34, h: 20, props: { fill: true, chan: 'R', body: true },
                         bind: { target: 'fx', param: 'meter' } }),
    makeBlock('scale', { x: 2.15, y: 8.8, w: 0.85, h: 20, props: { body: true } }),
    makeBlock('fader', { x: 3.0, y: 8.8, w: 2.6, h: 20, props: { body: true },
                         bind: { target: 'fx', param: 'faderDb' } }),
    makeBlock('button', { x: 1.24, y: 0, w: 3.62, h: 1.6, offset: 2.8, anchor: 'bottom',
                          props: { text: 'MUTE', style: 'mute' },
                          bind: { target: 'fx', param: 'mute' } }),
    makeBlock('name', { x: 0, y: 0, w: 6, h: 2.8, offset: 0, anchor: 'bottom' })
  ];
  return makeStripTemplate(out, { w: 6, h: STRIP_ROWS });
}

/** Шаблон МАСТЕРА (6u) — как канал: стерео-метр + M/I-слот + шкала + фейдер, MUTE снизу. */
export function masterTemplate() {
  const W = 6, s = 1;   // мастер = ширина канала (6u), есть место под M/I
  const out = [
    makeBlock('panner', { x: 0, y: 0, w: W, h: 4.8,
                          bind: { target: 'master', param: 'pan' } }),
    // PLAY | REC — как SOLO у каналов (та же строка). Действия (не параметры).
    makeBlock('button', { x: 0.25, y: 4.8, w: 2.7, h: 1.5,
      props: { text: 'PLAY', style: 'play', action: 'player_play' } }),
    makeBlock('button', { x: 3.05, y: 4.8, w: 2.7, h: 1.5,
      props: { text: 'REC', style: 'rec', action: 'rec_toggle' } }),
    makeBlock('led', { x: 1.1, y: 7.6, w: 2.6, h: 0.9, bind: { target: 'master', param: 'clip' } }),
    makeBlock('meter', { x: 1.2, y: 8.8, w: 0.34, h: 20, props: { fill: true, chan: 'L', body: true },
                         bind: { target: 'master', param: 'meter' } }),
    makeBlock('meter', { x: 1.62, y: 8.8, w: 0.34, h: 20, props: { fill: true, chan: 'R', body: true },
                         bind: { target: 'master', param: 'meter' } }),
    makeBlock('scale', { x: 2.95, y: 8.8, w: 0.75, h: 20, props: { body: true } }),
    makeBlock('fader', { x: 3.75, y: 8.8, w: 2.0, h: 20, props: { body: true },
                         bind: { target: 'master', param: 'faderDb' } }),
    makeBlock('button', { x: 0.3 * s, y: 0, w: 4.4 * s, h: 1.6, offset: 2.8, anchor: 'bottom',
      props: { text: 'MUTE', style: 'mute' }, bind: { target: 'master', param: 'mute' } }),
    makeBlock('name', { x: 0, y: 0, w: W, h: 2.8, offset: 0, anchor: 'bottom' })
  ];
  return makeStripTemplate(out, { w: W, h: STRIP_ROWS });
}

export function defaultTemplates() {
  return {
    channels: channelTemplate(),
    subgroup: subgroupTemplate(),
    aux: auxTemplate(),
    fx: fxTemplate(),
    master: masterTemplate()
  };
}

/** Старый контракт оставлен для совместимости редактора. */
export const defaultStripTemplate = channelTemplate;

export function defaultScreens() {
  return [
    makeScreen('mix', {
      zones: [
        makeZone('channels', { x: 0,  y: 0 }),
        makeZone('subgroup', { x: 16, y: 0 }),
        makeZone('aux',      { x: 19, y: 0 }),
        makeZone('fx',       { x: 21, y: 0 }),
        makeZone('master',   { x: 23, y: 0 })
      ]
    }),
    makeScreen('edit', { editSlots: 8 }),
    makeScreen('aux', { auxTabs: ['AUX 1', 'AUX 2', 'AUX 3', 'AUX 4'] }),
    makeScreen('fx',  { auxTabs: ['FX 1', 'FX 2', 'FX 3', 'FX 4'] })
  ];
}

/* ==========================================================================
   Сериализация: файл раскладки
   ========================================================================== */

export function exportLayout(layout) {
  return JSON.stringify({
    version: 1,
    templatesRev: TEMPLATES_REV,
    activeMode: layout.activeMode,
    screens: layout.screens
  }, null, 2);
}

/* ---------- Локальное автосохранение раскладки ----------
 *  Конструктор правит вид «на месте»; чтобы правки не терялись при
 *  перезагрузке страницы, раскладка копится в localStorage. Явное
 *  сохранение сессии по-прежнему уносит её на сервер вместе со звуком. */
const LOCAL_KEY = 'mixg.layout.v1';

export function saveLocalLayout(layout) {
  try { localStorage.setItem(LOCAL_KEY, exportLayout(layout)); }
  catch { /* хранилище недоступно — не критично */ }
}

export function loadLocalLayout() {
  try {
    const s = localStorage.getItem(LOCAL_KEY);
    if (!s) return null;
    return importLayout(s);
  } catch { return null; }
}

/** Миграция шаблонов при загрузке старой раскладки.
 *  Шины и мастер всегда стерео (решение пользователя):
 *   1) если нет панорамы — добавляем panner сверху (+4 клетки, сдвиг вниз);
 *   2) если метр один — раздваиваем на L/R рядом.
 *  Идемпотентно: уже обновлённые шаблоны не трогаем. */
function migrateTemplates(screen) {
  const tpls = screen.templates || {};
  for (const kind of ['aux', 'fx', 'subgroup', 'master']) {
    const t = tpls[kind];
    if (!t || !Array.isArray(t.blocks)) continue;

    // 1) Панорама сверху.
    if (!t.blocks.some(b => b.kind === 'panner')) {
      const H = 4;
      t.blocks.forEach(b => { b.y += H; });
      t.blocks.unshift(makeBlock('panner', {
        x: 0, y: 0, w: Math.min(6, t.w || 6), h: H,
        bind: { target: kind, param: 'pan' }
      }));
      t.h = (t.h || 0) + H;
    }

    // 2) Раздвоить метр на L/R (если он один и без chan).
    const meters = t.blocks.filter(b => b.kind === 'meter');
    if (meters.length === 1 && !meters[0].props?.chan) {
      const m = meters[0];
      m.props = Object.assign({}, m.props, { chan: 'L' });
      m.bind = { target: kind, param: 'meter' };
      m.w = Math.max(1, Math.min(m.w, 1));
      const r = makeBlock('meter', {
        x: m.x + 1, y: m.y, w: 1, h: m.h,
        props: { chan: 'R' }, bind: { target: kind, param: 'meter' }
      });
      t.blocks.push(r);
    }

    // 3) SOLO: у FX он нужен, у AUX — нет.
    const hasSolo = t.blocks.some(b => (b.bind || {}).param === 'solo');
    if (kind === 'fx' && !hasSolo) {
      // Найдём MUTE и вставим SOLO над ним.
      const mute = t.blocks.find(b => (b.bind || {}).param === 'mute');
      const y = mute ? mute.y : (t.h || 18) - 2;
      if (mute) mute.y += 2;
      const nm = t.blocks.find(b => b.kind === 'name');
      if (nm && nm.y >= y) nm.y += 2;
      t.blocks.push(makeBlock('button', {
        x: 0, y, w: 6, h: 2, props: { text: 'SOLO', style: 'solo' },
        bind: { target: 'fx', param: 'solo' }
      }));
      t.h = (t.h || 0) + 2;
    } else if (kind === 'aux' && hasSolo) {
      // AUX без solo: убираем блоки и задвигаем остальное вверх.
      t.blocks = t.blocks.filter(b => (b.bind || {}).param !== 'solo');
    }

    // 4) Клип-индикатор (всем шинам: общий клип по стерео).
    const hasLed = t.blocks.some(b => b.kind === 'led');
    if (!hasLed) {
      t.blocks.push(makeBlock('led', {
        x: 0, y: 0, w: 1, h: 1, bind: { target: kind, param: 'clip' }
      }));
    }

    // 5) Сабгруппе нужен SOLO (после шага 3 первым шёл только FX).
    if (kind === 'subgroup' && !t.blocks.some(b => (b.bind || {}).param === 'solo')) {
      const mute = t.blocks.find(b => (b.bind || {}).param === 'mute');
      const y = mute ? mute.y : (t.h || 18) - 2;
      if (mute) mute.y += 2;
      const nm = t.blocks.find(b => b.kind === 'name');
      if (nm && nm.y >= y) nm.y += 2;
      t.blocks.push(makeBlock('button', {
        x: 0, y, w: 6, h: 2, props: { text: 'SOLO', style: 'solo' },
        bind: { target: 'subgroup', param: 'solo' }
      }));
      t.h = (t.h || 0) + 2;
    }

    // 6) AUX-шине нужен MUTE (мониторная шина должна глушиться).
    if (kind === 'aux' && !t.blocks.some(b => (b.bind || {}).param === 'mute')) {
      const nm = t.blocks.find(b => b.kind === 'name');
      const y = nm ? nm.y : (t.h || 16);
      if (nm) nm.y += 2;
      t.blocks.push(makeBlock('button', {
        x: 0, y, w: 6, h: 2, props: { text: 'MUTE', style: 'mute' },
        bind: { target: 'aux', param: 'mute' }
      }));
      t.h = (t.h || 0) + 2;
    }
  }
}

export function importLayout(text) {
  const data = JSON.parse(text);
  if (!data || !Array.isArray(data.screens) || !data.screens.length)
    throw new Error('file is not a MIX.G layout');

  // Поднять счётчик id, чтобы новые блоки не конфликтовали со старыми.
  const bump = (id) => {
    const m = /_(\d+)$/.exec(id || '');
    if (m) nextId = Math.max(nextId, Number(m[1]) + 1);
  };
  data.screens.forEach(s => {
    (s.fixedBlocks || []).forEach(b => bump(b.id));
    (s.stripTemplate?.blocks || []).forEach(b => bump(b.id));
    (s.zones || []).forEach(z => bump(z.id));
    // Блоки шаблонов зон — тоже id, иначе новые могут совпасть со старыми.
    const tpls = s.templates || {};
    for (const k of Object.keys(tpls)) (tpls[k]?.blocks || []).forEach(b => bump(b.id));
  });

  // Миграция: в старых сессиях у AUX/FX не было панорамы. Добавляем её сверху
  // (сдвигая остальное вниз), чтобы у существующих шин появился паннер.
  data.screens.forEach(s => migrateTemplates(s));

  // Кодовые шаблоны — источник истины для ГЕОМЕТРИИ полос.
  // Если файл со старой версией шаблонов, берём шаблоны из кода, сохраняя
  // пользовательское: активный режим, ЗОНЫ и fixed-блоки экрана.
  const savedRev = data.templatesRev || 0;
  const useCodeTemplates = savedRev < TEMPLATES_REV;

  return {
    version: 1,
    templatesRev: TEMPLATES_REV,
    activeMode: data.activeMode || 'mix',
    screens: data.screens.map(s => {
      const base = makeScreen(s.mode || 'mix');
      const merged = Object.assign(base, s);
      if (useCodeTemplates) {
        // Свежие шаблоны из кода + свежая копия defaultScreens того же режима.
        const fresh = defaultScreens().find(x => x.mode === s.mode) || base;
        merged.templates = fresh.templates;
        merged.stripTemplate = fresh.stripTemplate;
      }
      return merged;
    })
  };
}
