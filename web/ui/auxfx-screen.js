/* ==========================================================================
   MIX.G — окна SEND AUX / SEND FX (посылы источников в выбранную шину).

   Стрипы посылов — ТЕ ЖЕ renderStripSkel, что в MIX/EDIT (структура по
   UI-скелету): ctx собирает strip-descriptor (KIND×VIEW=send), поэтому
   фейдер/панорама здесь — посыл, а mute/solo и метры — источник.
   Вкладки шин — в subtop (SENDFX/SENDAUX view).
   ========================================================================== */

import { renderStripSkel } from './renderer-skel.js';
import { makeSendCtx } from './strip-descriptor.js';

const el = (tag, cls, html) => {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  if (html != null) e.innerHTML = html;
  return e;
};

/* ZONE-ключ метра/полосы по KIND источника (strip|bus|fx) — как в MIX:
   метры источника берутся из той же зоны (channels/subgroup/fx). */
const zoneOfSourceKind = (k) => k === 'bus' ? 'subgroup' : k === 'fx' ? 'fx' : 'channels';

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

  // ---- лента стрипов посылов (как .stage в MIX: width:max-content, свайп) ----
  const grid = el('div', 'send-grid');
  // FX-шины всегда стерео; AUX может быть моно (тогда панорама посыла недоступна).
  const busStereo = (kind === 'fx') ? true : !!bus.stereo;
  const view = (kind === 'aux') ? 'sendAux' : 'sendFx';
  for (const src of sourceItems) {
    const sk = sourceKind ? sourceKind(src) : 'strip';
    // ctx целиком собирает дескриптор (KIND×VIEW=send): фейдер = уровень
    // посыла, панорама = панорама посыла, mute/solo/метры — источника.
    const ctx = makeSendCtx({
      src, bus, srcKind: sk,
      sendLevel, sendPan, onSend, onSendPan, onSendToggle,
      meterFor, meterForL, meterForR,
    });
    ctx.view = view;
    // Зона для метра/полосы — зона ИСТОЧНИКА в MIX: applyMeters находит
    // уровень по (kind, id) той же таблицей, что и в MIX.
    const zone = zoneOfSourceKind(sk);
    ctx.zone = zone;
    ctx.kind = sk;               // имя блока имени/вид (title и т.п.)
    const stripEl = renderStripSkel(ctx, { noPan: !busStereo });
    stripEl.dataset.zone = zone;
    stripEl.dataset.stripId = String(src.id ?? 0);
    // Выбранный в MIX источник остаётся подсвеченным и в окне посылов.
    if (selectedRef) {
      const ref = `${zone}:${src.id ?? 0}`;
      stripEl.dataset.ref = ref;
      if (ref === selectedRef) stripEl.classList.add('selected');
    }
    grid.appendChild(stripEl);
  }
  root.appendChild(grid);

  return root;
}
