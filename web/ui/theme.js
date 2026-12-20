/* ==========================================================================
   MIX.G — тема оформления (только Zed).

   В проекте оставлена одна тема — Zed (тёмная редакторная, спокойная).
   Палитра: почти чёрный сине-серый фон #1f2127, панели #2c2d32, подсветка
   #3e4043, разделители #313337, акцент #5ac1fe, вторичный #bfa079, текст
   #bfbdb6.

   Тема = { tokens: {...}, views?: { Knob?, Meter?, Panner? } }.
   Логика никогда не знает о конкретной теме — берёт цвета/формы из
   getTheme().tokens или через соответствующий View.
   ========================================================================== */

/* ---------- Токены Zed ---------- */
export const ZED_TOKENS = {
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

/* Старое имя (для совместимости с импортами).
   Остальные темы (ref/aurora/default/live/lmx) удалены. */
export const REF_TOKENS = ZED_TOKENS;

/* ---------- Реестр тем (одна) ---------- */
export const THEMES = {
  zed: { name:'Zed', desc:'тёмная редакторная, спокойная', tokens: ZED_TOKENS },
};

let _currentId = 'zed';
export function currentThemeId() { return _currentId; }
export function getTheme() { return THEMES.zed; }
export function getTokens() { return THEMES.zed.tokens; }

/* Применить тему: data-theme + CSS-переменные на :root.
   Любой переданный id (старый сохранённый 'ref','aurora',…) ведёт на Zed. */
export function applyTheme(id) {
  const t = THEMES.zed;
  _currentId = 'zed';
  const root = document.documentElement;
  root.setAttribute('data-theme', 'zed');
  for (const [k, v] of Object.entries(t.tokens)) {
    if (typeof v === 'string' && !k.startsWith('m')) root.style.setProperty('--' + kebab(k), v);
  }
  // фон страницы — токен bodyBg (может быть градиентом / var()).
  if (t.tokens.bodyBg) root.style.setProperty('--theme-body-bg', t.tokens.bodyBg);
  // CSS-переменные DOM-View (fader/led/button/toggle/slider/select) — по теме.
  try { applyViewVars(name => pickView(name), t.tokens); } catch (e) { /* ignore */ }
  try { localStorage.setItem('mixg.theme', 'zed'); } catch { /* ignore */ }
  // уведомить слушателей (canvas-рисователи перерисуются).
  notifyThemeChange({ id: 'zed', tokens: t.tokens });
  return 'zed';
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
  const cols = t.meterGrad || ZED_TOKENS.meterGrad;
  for (let i = 0; i < 4; ++i) grad.addColorStop(stops[i], cols[i]);
  return grad;
}
