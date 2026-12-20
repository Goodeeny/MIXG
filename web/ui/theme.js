/* ==========================================================================
   MIX.G — единая система тем (гибрид B+A).

   B — View: интерфейс «как рисовать» (DOM-компоненты и canvas-рисователи),
       отделён от логики (значение/события живут в компоненте).
   A — tokens: значения вида (цвета/радиусы/толщины/формы) в одном словаре.

   Тема = { tokens: {...}, views?: { Knob?, Meter?, Panner? } }.
   Простая тема задаёт ТОЛЬКО tokens (минимум кода). Сложная — переопределяет
   нужные views. Логика никогда не знает о конкретной теме — берёт цвета/формы
   из getTheme().tokens или через соответствующий View.
   ========================================================================== */

/* ---------- Токены по умолчанию (референс «железка») ---------- */
export const REF_TOKENS = {
  bg:'#252525', panel:'#1c1e24', panel2:'#23262e', raised:'#2b2f38',
  edge:'#33373f', edgeHi:'#414755', edgeLo:'#0c0e11',
  txt:'#d8dbe2', dim:'#8b909a', faint:'#5b606a',
  ok:'#3ddc84', warn:'#ffd54f', danger:'#ff5252', info:'#4fc3f7',
  a1:'#3ddc84', a2:'#4fc3f7', a3:'#b07cf0', a4:'#ffb74d',
  a5:'#f06292', a6:'#4db6ac', a7:'#ffd54f', a8:'#90a4ae',
  // Вид canvas-компонентов:
  knobStyle:'solid',            // solid | flat
  knobBody:['#9a9fa6','#6f757d','#4a4f56'],  // радиальный градиент диска
  knobIndicator:'#afafaf',
  meterGrad:['#00ff00','#00ff00','#ffff00','#ff0000'], // низ..верх (стопы 0,.6,.85,1)
  meterPeak:'#ffffff',
  bodyBg:'radial-gradient(1400px 700px at 25% -15%, #1f2229 0%, var(--bg) 65%)',
};

/* ---------- Тема AURORA ---------- */
const AURORA_TOKENS = {
  ...REF_TOKENS,
  bg:'#0e1116', panel:'#161a21', panel2:'#1b2029', raised:'#232a35',
  edge:'#2a3340', edgeHi:'#39465a', edgeLo:'#0a0c10',
  txt:'#e6ebf2', dim:'#9aa6b6', faint:'#5f6b7a',
  ok:'#34d399', warn:'#fbbf24', danger:'#f87171', info:'#38bdf8',
  a1:'#34d399', a2:'#38bdf8', a3:'#a78bfa', a4:'#fbbf24',
  a5:'#f472b6', a6:'#2dd4bf', a7:'#fcd34d', a8:'#93a3b8',
  knobStyle:'solid',
  knobBody:['#46566b','#2a3340','#161d26'],
  knobIndicator:'#9fb0c4',
  meterGrad:['#0ea5a0','#34d399','#fbbf24','#f87171'],
  bodyBg:'radial-gradient(1200px 620px at 18% -12%, #18202b 0%, transparent 60%), radial-gradient(1000px 520px at 100% 0%, #101821 0%, transparent 55%), var(--bg)',
};

/* ---------- Live (плоская) ---------- */
const LIVE_TOKENS = {
  ...REF_TOKENS,
  bg:'#14161a', panel:'#1c1e24', panel2:'#23262e', raised:'#2b2f38',
  edge:'#33373f', edgeHi:'#414755', edgeLo:'#0c0e11',
  txt:'#d8dbe2', dim:'#8b909a', faint:'#5b606a',
  ok:'#05ee00', warn:'#ab9c37', danger:'#e40000', info:'#2d7f83',
  a1:'#ab9c37', a2:'#ab9c37', a3:'#ab9c37', a4:'#ab9c37',
  a5:'#ab9c37', a6:'#ab9c37', a7:'#ab9c37', a8:'#ab9c37',
  knobStyle:'solid',
  knobBody:['#9a9fa6','#6f757d','#4a4f56'],
  knobIndicator:'#afafaf',
  meterGrad:['#05ee00','#05ee00','#05ee00','#05ee00'],
  bodyBg:'#14161a',
};

/* ---------- LMX (простая) ---------- */
const LMX_TOKENS = {
  ...REF_TOKENS,
  bg:'#14171b', panel:'#1c2127', panel2:'#232a31', raised:'#232a31',
  edge:'#2e3740', edgeHi:'#3a4550', edgeLo:'#0f1216',
  txt:'#d7dee6', dim:'#8b94a0', faint:'#5b6470',
  ok:'#3ddc84', warn:'#ffd23f', danger:'#ff5252', info:'#4ea3ff',
  a1:'#4ea3ff', a2:'#3ddc84', a3:'#b07cf0', a4:'#ffb74d',
  a5:'#f06292', a6:'#4db6ac', a7:'#ffd23f', a8:'#90a4ae',
  knobStyle:'solid',
  knobBody:['#9a9fa6','#6f757d','#4a4f56'],
  knobIndicator:'#afafaf',
  bodyBg:'#14171b',
};

/* ---------- ZED (редакторная, тёмная, спокойная) ----------
   Палитра по интерфейсу редактора Zed: почти чёрный сине-серый фон #1f2127,
   панели #2c2d32, подсветка на 2 тона светлее #3e4043, тонкие разделители
   #313337, акцент #5ac1fe, вторичный #bfa079, текст #bfbdb6. */
const ZED_TOKENS = {
  ...REF_TOKENS,
  bg:'#1f2127', panel:'#2c2d32', panel2:'#26282e', raised:'#333640',
  edge:'#3a3d44', edgeHi:'#4a4e58', edgeLo:'#14161b',
  txt:'#bfbdb6', dim:'#8c8a86', faint:'#6a6d74',
  ok:'#7fd88f', warn:'#bfa079', danger:'#ef7177', info:'#5ac1fe',
  a1:'#7fd88f', a2:'#5ac1fe', a3:'#a99de0', a4:'#d8b06a',
  a5:'#d98ba5', a6:'#6fc7c0', a7:'#c9c08a', a8:'#9aa5b1',
  knobStyle:'solid',
  knobBody:['#4a4e58','#33363d','#24262c'],
  knobIndicator:'#5ac1fe',
  meterGrad:['#7fd88f','#7fd88f','#d8b06a','#ef7177'],
  meterPeak:'#e6e6df',
  bodyBg:'#1f2127',
};

/* ---------- Стандарт (объёмный, зелёно-серый) ---------- */
const DEFAULT_TOKENS = {
  ...REF_TOKENS,
  a1:'#5bd6a4', a2:'#5bd6a4', a3:'#7fb8ff', a4:'#e6b85c',
  knobStyle:'solid',
  knobBody:['#3f4650','#282c35','#15181e'],
  knobIndicator:'#c0c6cf',
  meterGrad:['#22c55e','#4ade80','#facc15','#ef4444'],
  bodyBg:'radial-gradient(1300px 680px at 30% -10%, #1e232b 0%, var(--bg) 62%)',
};

/* ---------- Реестр тем ---------- */
export const THEMES = {
  ref:    { name:'Референс', desc:'1:1 approved-референс',     tokens: REF_TOKENS },
  aurora: { name:'Aurora',   desc:'графит + циан, стекло',      tokens: AURORA_TOKENS,
            views: { Knob: GlassKnobView } },
  default:{ name:'Стандарт', desc:'объёмный, зелёно-серый',      tokens: DEFAULT_TOKENS },
  live:   { name:'Live',     desc:'плоская, янтарный акцент',    tokens: LIVE_TOKENS },
  lmx:    { name:'LMX',      desc:'плоская, синий акцент',       tokens: LMX_TOKENS },
  zed:    { name:'Zed',      desc:'тёмная редакторная, спокойная', tokens: ZED_TOKENS },
};

let _currentId = 'ref';
export function currentThemeId() { return _currentId; }
export function getTheme() { return THEMES[_currentId] || THEMES.ref; }
export function getTokens() { return getTheme().tokens; }

/* Применить тему: data-theme + CSS-переменные на :root. */
export function applyTheme(id) {
  const t = THEMES[id] || THEMES.ref;
  _currentId = THEMES[id] ? id : 'ref';
  const root = document.documentElement;
  root.setAttribute('data-theme', _currentId);
  for (const [k, v] of Object.entries(t.tokens)) {
    if (typeof v === 'string' && !k.startsWith('m')) root.style.setProperty('--' + kebab(k), v);
  }
  // фон страницы — токен bodyBg (может быть градиентом / var()).
  if (t.tokens.bodyBg) root.style.setProperty('--theme-body-bg', t.tokens.bodyBg);
  // CSS-переменные DOM-View (fader/led/button/toggle/slider/select) — по теме.
  try { applyViewVars(name => pickView(name), t.tokens); } catch (e) { /* ignore */ }
  try { localStorage.setItem('mixg.theme', _currentId); } catch { /* ignore */ }
  // уведомить слушателей (canvas-рисователи перерисуются).
  notifyThemeChange({ id: _currentId, tokens: t.tokens });
  return _currentId;
}

/* Реестр слушателей темы: вместо document.addEventListener на КАЖДЫЙ
   knob/fader/panner (сотни) — один реестр, чистка мёртвых по fn.__dead
   (или fn() → false). Слушатель сам знает, жив ли его DOM. */
const _themeSubs = new Set();
export function onThemeChange(fn) {
  if (typeof fn !== 'function') return () => {};
  _themeSubs.add(fn);
  return () => { _themeSubs.delete(fn); };
}
function notifyThemeChange(detail) {
  for (const fn of [..._themeSubs]) {
    try {
      if (fn.__dead && fn.__dead()) { _themeSubs.delete(fn); continue; }
      fn(detail);
    } catch { _themeSubs.delete(fn); }
  }
}

function kebab(s) { return s.replace(/[A-Z]/g, m => '-' + m.toLowerCase()); }

/* ---------- View-интерфейс (B) ----------
   Визуализация вынесена в views.js. Тема может подменить любой View
   через themes.x.views = { Knob, Meter, Panner, Fader, ... }. Логика — в компонентах. */
import { DEFAULT_VIEWS, GlassKnobView, ArcIndicatorView, applyViewVars } from './views.js';

export const DefaultKnobView  = DEFAULT_VIEWS.Knob;
export const DefaultMeterView = DEFAULT_VIEWS.Meter;
export const DefaultPannerView= DEFAULT_VIEWS.Panner;

function pickView(name) { return (getTheme().views && getTheme().views[name]) || DEFAULT_VIEWS[name]; }
export function knobView()   { return pickView('Knob'); }
export function meterView()  { return pickView('Meter'); }
export function pannerView() { return pickView('Panner'); }
export function arcView()    { return pickView('Arc') || ArcIndicatorView; }
export function viewOf(name) { return pickView(name); }

/* Метр: градиент из токенов meterGrad (для CSS/утилит, где нужен CanvasGradient). */
export function meterGradient(g, h, t) {
  const grad = g.createLinearGradient(0, h, 0, 0);
  const stops = [0, 0.6, 0.85, 1];
  const cols = t.meterGrad || REF_TOKENS.meterGrad;
  for (let i = 0; i < 4; ++i) grad.addColorStop(stops[i], cols[i]);
  return grad;
}
