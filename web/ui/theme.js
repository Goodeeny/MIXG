/* ==========================================================================
   MIX.G — тема оформления (только Default).

   В проекте оставлена одна тема — Default (тёмная, спокойная; на основе
   UI-скелета). Палитра: фон #15171c, панели #20242c, разделители #2e343f,
   акцент #4fc3f7, текст #d8dbe2.

   Тема = { tokens: {...}, views?: { Knob?, Meter?, Panner? } }.
   Логика никогда не знает о конкретной теме — берёт цвета/формы из
   getTheme().tokens или через соответствующий View.
   ========================================================================== */

/* ---------- Токены Default ---------- */
export const DEFAULT_TOKENS = {
  bg:'#15171c', panel:'#20242c', panel2:'#1b1e25', raised:'#262b34',
  edge:'#2e343f', edgeHi:'#3d4553', edgeLo:'#0c0e11',
  txt:'#d8dbe2', dim:'#8b909a', faint:'#5b606a',
  ok:'#3ddc84', warn:'#ffd54f', danger:'#ff5252', info:'#4fc3f7',
  a1:'#3ddc84', a2:'#4fc3f7', a3:'#b07cf0', a4:'#ffb74d',
  a5:'#f06292', a6:'#4db6ac', a7:'#ffd54f', a8:'#90a4ae',
  knobStyle:'flat',
  knobBody:['#4a4e58','#33363d','#24262c'],
  knobIndicator:'#4fc3f7',
  meterGrad:['#3ddc84','#3ddc84','#ffd54f','#ff5252'],
  meterPeak:'#eef3f8',
  segmentedMeter:true,
  meterPre:'#0a2e1d',   // входной (pre-fader) — тёмно-зелёный
  // Ручка фейдера — плоская прямоугольная «пластина» (как в Zed/скелете),
  // а не круглый SVG-кап.
  capStyle:'plate',
  knobTrack:true,
  bodyBg:'#15171c',
};

/* Старые имена (для совместимости с импортами). */
export const ZED_TOKENS = DEFAULT_TOKENS;
export const REF_TOKENS = DEFAULT_TOKENS;

/* ---------- Реестр тем (одна) ---------- */
export const THEMES = {
  default: { name:'Default', desc:'dark, calm (skeleton)', tokens: DEFAULT_TOKENS },
};

let _currentId = 'default';
export function currentThemeId() { return _currentId; }
export function getTheme() { return THEMES.default; }
export function getTokens() { return THEMES.default.tokens; }

/* Применить тему: data-theme + CSS-переменные на :root.
   Любой переданный id (старый сохранённый 'zed','ref','aurora',…) ведёт на Default. */
export function applyTheme(id) {
  const t = THEMES.default;
  _currentId = 'default';
  const root = document.documentElement;
  root.setAttribute('data-theme', 'default');
  for (const [k, v] of Object.entries(t.tokens)) {
    if (typeof v === 'string' && !k.startsWith('m')) root.style.setProperty('--' + kebab(k), v);
  }
  // фон страницы — токен bodyBg (может быть градиентом / var()).
  if (t.tokens.bodyBg) root.style.setProperty('--theme-body-bg', t.tokens.bodyBg);
  // CSS-переменные DOM-View (fader/led/button/toggle/slider/select) — по теме.
  try { applyViewVars(name => pickView(name), t.tokens); } catch (e) { /* ignore */ }
  try { localStorage.setItem('mixg.theme', 'default'); } catch { /* ignore */ }
  // уведомить слушателей (canvas-рисователи перерисуются).
  notifyThemeChange({ id: 'default', tokens: t.tokens });
  return 'default';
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
  const cols = t.meterGrad || DEFAULT_TOKENS.meterGrad;
  for (let i = 0; i < 4; ++i) grad.addColorStop(stops[i], cols[i]);
  return grad;
}
