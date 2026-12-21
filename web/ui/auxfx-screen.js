/* ==========================================================================
   MIX.G — окна SEND AUX / SEND FX (посылы источников в выбранную шину).

   Стрипы посылов — те же renderStrip, что и в MIX: ctx собирает
   strip-descriptor (KIND×VIEW=send), так что фейдер/панорама здесь —
   посыл, а mute/solo и метры — источник. Вкладки шин — в subtop.
   ========================================================================== */

import { renderStrip } from './renderer.js';
import { channelTemplate } from './layout-model.js';
import { makeSendCtx } from './strip-descriptor.js';

const el = (tag, cls, html) => {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  if (html != null) e.innerHTML = html;
  return e;
};

/* Шаблоны посыла:
   - стерео-шина: канальный шаблон целиком (панорама = ПАНОРАМА ПОСЫЛА);
   - моно-шина: без блока панорамы (панорама недоступна). */
function sendTemplate(stereo, hU) {
  // Без кэша: шаблон дешёвый, а кэш по (stereo, hU) рисковал отдать
  // устаревший вариант при переключении AUX↔FX (пропадала панорама).
  let tpl = channelTemplate();
  // Высота = высоте доступной области (как в MIX), чтобы стрип не обрезался.
  if (hU && hU > 0) tpl = { ...tpl, h: hU };
  if (!stereo) {
    tpl = { ...tpl, blocks: tpl.blocks.filter(b => b.kind !== 'panner') };
  }
  return tpl;
}

/* ---------- Вкладки шин (для subtop) ----------
   Выглядят 1:1 как вкладки EDIT (.edit-tabs > .edit-tab). Кнопки добавления
   здесь нет — AUX/FX создаются в SETTINGS → CFG. */
export function buildAuxTabs({ kind, busItems, activeBus, onSelectBus }) {
  const tabs = el('div', 'edit-tabs');
  if (!busItems.length) {
    tabs.appendChild(el('div', 'auxfx-empty',
      kind === 'aux' ? 'No AUX buses yet — create one in SETTINGS → CFG' : 'No FX channels yet — create one in SETTINGS → CFG'));
  }
  busItems.forEach((bus, i) => {
    const t = el('button', 'edit-tab' + (i === activeBus ? ' active' : ''), bus.name);
    t.style.setProperty('--fc', `var(${bus.color})`);
    t.addEventListener('click', () => onSelectBus(i));
    tabs.appendChild(t);
  });
  return tabs;
}

/* ---------- Окно AUX / FX ---------- */
export function renderAuxFxScreen({
  screen, kind, busItems, sourceItems, activeBus, onSelectBus,
  sourceKind, sendLevel, sendPan, onSend, onSendPan, onSendToggle,
  meterFor, meterForL, meterForR, stripH = 0, showTabs = true, selectedRef = null
}) {
  const root = el('div', 'auxfx-screen');

  // ---- вкладки шин (если не вынесены в subtop) ----
  if (showTabs) {
    root.appendChild(buildAuxTabs({ kind, busItems, activeBus, onSelectBus }));
  }

  const bus = busItems[activeBus];
  if (!bus) return root;

  // ---- сетка стрипов посылов (как канальные стрипы MIX) ----
  const grid = el('div', 'send-grid');
  // FX-шины всегда стерео; AUX может быть моно (тогда панорама недоступна).
  const busStereo = (kind === 'fx') ? true : !!bus.stereo;
  const tpl = sendTemplate(busStereo, stripH);
  const view = (kind === 'aux') ? 'sendAux' : 'sendFx';
  for (const src of sourceItems) {
    // ctx целиком собирает дескриптор (KIND×VIEW=send): фейдер = уровень
    // посыла, панорама = панорама посыла, mute/solo/метры — источника.
    const ctx = makeSendCtx({
      src, bus,
      srcKind: sourceKind ? sourceKind(src) : 'strip',
      sendLevel, sendPan, onSend, onSendPan, onSendToggle,
      meterFor, meterForL, meterForR,
    });
    ctx.view = view;
    const stripEl = renderStrip(screen, tpl, ctx, { hideName: true });
    // Выбранный в MIX источник остаётся подсвеченным и в окне посылов.
    if (selectedRef) {
      const kindKey = sourceKind ? sourceKind(src) : 'strip';
      const zone = kindKey === 'strip' ? 'channels' : kindKey === 'bus' ? 'subgroup' : kindKey;
      stripEl.dataset.ref = `${zone}:${src.id ?? 0}`;
      if (`${zone}:${src.id ?? 0}` === selectedRef) stripEl.classList.add('selected');
    }
    grid.appendChild(stripEl);
  }
  root.appendChild(grid);

  return root;
}
