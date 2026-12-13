/* ==========================================================================
   MIX.G — режимы AUX и FX (эк ран П О С Ы Л О В).

   Отдельно от стрипов самих шин (те в MIX по топ-меню FX/AUX). Здесь:
   вкладки шин + стрипы ПОСЫЛОВ каналов, оформленные как стрипы MIX
   (метр / шкала / фейдер / имя).
   ========================================================================== */

import { renderStrip } from './renderer.js';
import { channelTemplate } from './layout-model.js';

const el = (tag, cls, html) => {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  if (html != null) e.innerHTML = html;
  return e;
};

const SEND_MIN = -60, SEND_MAX = 6;

/* Шаблоны посыла:
   - стерео-шина: канальный шаблон целиком (панорама = ПАНОРАМА ПОСЫЛА);
   - моно-шина: без блока панорамы (панорама недоступна). */
let _sendTplStereo = null, _sendTplMono = null, _sendTplH = 0;
function sendTemplate(stereo, hU) {
  if (_sendTplH !== hU) { _sendTplStereo = null; _sendTplMono = null; _sendTplH = hU; }
  if (stereo && _sendTplStereo) return _sendTplStereo;
  if (!stereo && _sendTplMono) return _sendTplMono;
  let tpl = channelTemplate();
  // Высота = высоте доступной области (как в MIX), чтобы стрип не обрезался.
  if (hU && hU > 0) tpl = { ...tpl, h: hU };
  if (!stereo) {
    tpl = { ...tpl, blocks: tpl.blocks.filter(b => b.kind !== 'panner') };
  }
  if (stereo) _sendTplStereo = tpl; else _sendTplMono = tpl;
  return tpl;
}

/* ---------- Один фейдер посыла ---------- */
function sendStrip(source, level, { onChange, meterValue }) {
  const s = el('div', 'send-strip');
  s.style.setProperty('--fc', `var(${source.color})`);

  const name = el('div', 'send-name', source.name);
  name.style.color = `var(${source.color})`;

  const meter = el('div', 'send-meter');
  const bar = el('div', 'send-meter-bar');
  meter.appendChild(bar);

  const fader = el('div', 'send-fader');
  const track = el('div', 'send-track');
  const fill = el('div', 'send-fill');
  const cap = el('div', 'send-cap');
  fader.append(track, fill, cap);

  const value = el('div', 'send-value');

  // −∞ за пределами шкалы: посыл выключен (kSendOffDb в движке).
  let v = level <= SEND_MIN ? SEND_MIN : level;

  const showValue = () => {
    const off = v <= SEND_MIN;
    value.textContent = off ? '−∞' : (v > 0 ? '+' : '') + v.toFixed(1);
    value.classList.toggle('off', off);
    fill.classList.toggle('off', off);
  };

  const layout = () => {
    const H = fader.clientHeight || 220, pad = 12, capH = 26;
    const usable = H - 2 * pad;
    const frac = Math.max(0, Math.min(1, (SEND_MAX - v) / (SEND_MAX - SEND_MIN)));
    const y = pad + frac * usable;
    cap.style.top = (y - capH / 2) + 'px';
    fill.style.top = (y + capH / 2) + 'px';
    fill.style.bottom = pad + 'px';
  };

  let drag = null;
  const onMove = (e) => {
    if (!drag) return;
    const H = fader.clientHeight || 220, pad = 12, usable = H - 2 * pad;
    const r = fader.getBoundingClientRect();
    const frac = Math.max(0, Math.min(1, (e.clientY - r.top - pad) / usable));
    v = SEND_MAX - frac * (SEND_MAX - SEND_MIN);
    // В самом низу — «выключено»: посыл уходит в kSendOffDb.
    if (v <= SEND_MIN + 0.5) v = SEND_MIN;
    layout(); showValue(); onChange?.(v);
  };
  const onUp = () => {
    if (!drag) return; drag = null;
    window.removeEventListener('pointermove', onMove);
    window.removeEventListener('pointerup', onUp);
    window.removeEventListener('pointercancel', onUp);
  };
  cap.addEventListener('pointerdown', e => {
    if (e.button !== 0 && e.button !== undefined) return;
    e.preventDefault();
    drag = true;
    window.addEventListener('pointermove', onMove);
    window.addEventListener('pointerup', onUp);
    window.addEventListener('pointercancel', onUp);
  });
  // Двойной клик — ноль дБ (обычное положение посыла).
  cap.addEventListener('dblclick', () => { v = 0; layout(); showValue(); onChange?.(v); });

  requestAnimationFrame(layout);
  showValue();

  let alive = true;
  const tick = () => {
    if (!alive) return;
    bar.style.height = (Math.max(0, Math.min(1, meterValue?.() ?? 0)) * 100) + '%';
    requestAnimationFrame(tick);
  };
  requestAnimationFrame(tick);

  s.append(name, meter, fader, value);
  s._stop = () => { alive = false; };
  return s;
}

/* ---------- Вкладки шин (для subtop) ---------- */
export function buildAuxTabs({ kind, busItems, activeBus, onSelectBus, onAddBus }) {
  const tabs = el('div', 'auxfx-tabs');
  if (!busItems.length) {
    tabs.appendChild(el('div', 'auxfx-empty',
      kind === 'aux' ? 'AUX-шин пока нет — создайте первую' : 'FX-каналов пока нет — создайте первый'));
  }
  busItems.forEach((bus, i) => {
    const t = el('button', 'auxfx-tab' + (i === activeBus ? ' active' : ''), bus.name);
    t.style.setProperty('--fc', `var(${bus.color})`);
    t.addEventListener('click', () => onSelectBus(i));
    tabs.appendChild(t);
  });
  const add = el('button', 'auxfx-add', '+ ' + (kind === 'aux' ? 'AUX' : 'FX'));
  add.addEventListener('click', () => onAddBus?.());
  tabs.appendChild(add);
  return tabs;
}

/* ---------- Окно AUX / FX ---------- */
export function renderAuxFxScreen({
  screen, kind, busItems, sourceItems, activeBus, onSelectBus,
  onAddBus, sendLevel, sendPan, onSend, onSendPan, onSendToggle,
  meterFor, meterForL, meterForR, stripH = 0, showTabs = true
}) {
  const root = el('div', 'auxfx-screen');

  // ---- вкладки шин (если не вынесены в subtop) ----
  if (showTabs) {
    root.appendChild(buildAuxTabs({ kind, busItems, activeBus, onSelectBus, onAddBus }));
  }

  const bus = busItems[activeBus];
  if (!bus) return root;

  // ---- заголовок выбранной шины ----
  const head = el('div', 'auxfx-head');
  const title = el('div', 'auxfx-title',
    kind === 'aux' ? 'Мониторные посылы' : 'Посылы в эффекты');
  const target = el('div', 'auxfx-target', `→ ${bus.name}`);
  target.style.color = `var(${bus.color || '--a1'})`;
  head.append(title, target);
  root.appendChild(head);

  // ---- сетка стрипов посылов (как канальные стрипы MIX) ----
  const grid = el('div', 'send-grid');
  // FX-шины всегда стерео; AUX может быть моно (тогда панорама недоступна).
  const busStereo = (kind === 'fx') ? true : !!bus.stereo;
  const tpl = sendTemplate(busStereo, stripH);
  for (const src of sourceItems) {
    const level = sendLevel ? sendLevel(src, bus) : -200;
    const pan = sendPan ? (sendPan(src, bus) ?? 0) : 0;
    // ctx полосы-посыла: фейдер = уровень посыла, панорама = ПАНОРАМА ПОСЫЛА
    // (свой sendPan, не зависит от pan канала); mute/solo — канала; метры — канала.
    const ctx = {
      scope: 'template', zone: 'send', item: src, color: src.color,
      title: () => src.name,
      titleColor: () => src.color,
      value: (p) => p === 'pan' ? pan
                  : p === 'faderDb' ? (level <= SEND_MIN ? SEND_MIN : level) : 0,
      set: (p, v) => {
        if (p === 'faderDb') onSend?.(src, bus, v);
        else if (p === 'pan') onSendPan?.(src, bus, v);
      },
      state: (p) => (p === 'mute' ? !!src.mute : p === 'solo' ? !!src.solo : false),
      toggle: (p, on) => onSendToggle?.(src, p, on),
      level: ()=> meterFor?.(src) ?? 0,
      levelL: () => meterForL?.(src) ?? (meterFor?.(src) ?? 0),
      levelR: () => meterForR?.(src) ?? (meterFor?.(src) ?? 0),
    };
    grid.appendChild(renderStrip(screen, tpl, ctx));
  }
  root.appendChild(grid);

  return root;
}
