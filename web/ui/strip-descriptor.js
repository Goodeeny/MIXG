/* ==========================================================================
   MIX.G — дескриптор универсального стрипа.

   ОДИН стрип (renderStrip) и один набор контролов, но два независимых
   измерения, описанных ДАННЫМИ:

     KIND — ЧТО это за сущность (канал / сабгруппа / AUX / FX / мастер):
            какой target у API, какой ключ у фейдера/панорамы, что за метры.
     VIEW — ГДЕ стрип показан (mix / edit / sendAux / sendFx):
            чем управляют контролы. В SEND фейдер = уровень ПОСЫЛА,
            панорама = панорама ПОСЫЛА, при этом mute/solo и метры — канала.

   Это чистые данные + маленькие фабрики ctx. Никакой вёрстки здесь нет:
   вёрстка и раскрисовка контролов — по-прежнему в renderer.js/reference.css.

   Прототип: поведение 1:1 с текущим кодом (sendStrip-путь и MIX-ctx).
   ========================================================================== */

/* ---------- KIND: что за сущность ---------- */
export const KIND = {
  strip:  { target: 'strip',  gainKey: 'faderDb', panKey: 'pan', hasPan: true,  slotKind: 'strip'  },
  bus:    { target: 'bus',    gainKey: 'faderDb', panKey: 'pan', hasPan: true,  slotKind: 'bus'    },
  aux:    { target: 'aux',    gainKey: 'faderDb', panKey: 'pan', hasPan: 'stereo', slotKind: 'aux' },
  fx:     { target: 'fx',     gainKey: 'faderDb', panKey: 'pan', hasPan: true,  slotKind: 'fx'     },
  master: { target: 'master', gainKey: 'gainDb',  panKey: 'pan', hasPan: true,  slotKind: 'master' },
};

/* Вид сущности по объекту (session.strips / buses / auxes / fx / master). */
export function kindOfItem(item, session) {
  if (!item || !session) return 'strip';
  if (item === session.master) return 'master';
  if ((session.auxes || []).includes(item))  return 'aux';
  if ((session.fx || []).includes(item))     return 'fx';
  if ((session.buses || []).includes(item))  return 'bus';
  return 'strip';
}

/* ---------- VIEW: где показан стрип ---------- */
export const VIEW = {
  // В MIX/EDIT контролы — «свои» параметры сущности.
  mix:     { fader: 'faderDb', pan: 'pan',     faderIsSend: false, hasPan: true,  meter: 'post' },
  edit:    { fader: 'faderDb', pan: 'pan',     faderIsSend: false, hasPan: true,  meter: 'post' },
  // В SEND фейдер/панорама — посыла; mute/solo и метры — источника.
  sendAux: { fader: 'send',    pan: 'sendPan', faderIsSend: true,  hasPan: true,  meter: 'source' },
  sendFx:  { fader: 'send',    pan: 'none',    faderIsSend: true,  hasPan: false, meter: 'source' },
};

/* VIEW по зоне (zone kind из layout-model) для MIX/EDIT. */
export function viewForZone(zoneKind) {
  return zoneKind === 'edit' ? 'edit' : 'mix';
}

/* ZONE-ключ (как в layout-model ZONE_KINDS) по KIND — для меток/чипов. */
export function zoneOfKind(kind) {
  return kind === 'bus' ? 'subgroup' : kind === 'strip' ? 'channels'
       : kind === 'aux' ? 'aux' : kind === 'fx' ? 'fx' : 'master';
}

/* ---------- Шкала посыла (совпадает с auxfx-screen) ---------- */
export const SEND_MIN = -60, SEND_MAX = 6;

/* ---------- Фабрика ctx для VIEW=send (окна SEND FX / SEND AUX) ----------
   Интерфейс ctx — тот же, что ждёт renderStrip/renderBlock:
   value(p) / set(p,v) / state(p) / toggle(p,on) / level()/levelL()/levelR().

   Хосты передают только:
     src, bus, kindOf(src), sendLevel, sendPan,
     onSend(src,bus,level), onSendPan(src,bus,pan), onSendToggle(src,p,on),
     meterFor/meterForL/meterForR.
   Никакого __kind в объектах больше не нужно. */
export function makeSendCtx({
  src, bus, srcKind, sendLevel, sendPan,
  onSend, onSendPan, onSendToggle,
  meterFor, meterForL, meterForR,
}) {
  const level = sendLevel ? sendLevel(src, bus) : -200;
  const pan   = sendPan ? (sendPan(src, bus) ?? 0) : 0;
  return {
    scope: 'template', zone: 'send', item: src, color: src.color,
    srcKind: srcKind || 'strip',
    title: () => src.name,
    titleColor: () => src.color,
    // В SEND видны только два управляемых параметра: уровень и панорама посыла.
    value: (p) => p === 'pan' ? pan
                : p === 'faderDb' ? (level <= SEND_MIN ? SEND_MIN : level) : 0,
    set: (p, v) => {
      if (p === 'faderDb') onSend?.(src, bus, v);
      else if (p === 'pan') onSendPan?.(src, bus, v);
    },
    // mute/solo относятся к ИСТОЧНИКУ, не к посылу.
    state: (p) => (p === 'mute' ? !!src.mute : p === 'solo' ? !!src.solo : false),
    toggle: (p, on) => onSendToggle?.(src, p, on),
    level:  () => meterFor?.(src) ?? 0,
    levelL: () => meterForL?.(src) ?? (meterFor?.(src) ?? 0),
    levelR: () => meterForR?.(src) ?? (meterFor?.(src) ?? 0),
  };
}

/* ZONE-ключ → KIND (обратная к zoneOfKind). */
export function entityKindOfZone(zone) {
  return zone === 'channels' ? 'strip' : zone === 'subgroup' ? 'bus'
       : zone === 'aux' ? 'aux' : zone === 'fx' ? 'fx'
       : zone === 'master' ? 'master' : (zone || 'strip');
}

/* ---------- Фабрика ctx для VIEW=mix/edit ----------
   Единственный путь крисовки стрипа в MIX/EDIT: renderStrip/renderBlock
   получают ctx отсюда. Вся «специфика сущностей» (мастер: gainDb, limiter,
   emergency; ключи API) — внутри дескриптора, а не в index.html.

   onParam(item, kind, param, value) — запись параметра в движок (sendParam).
   onToggle(item, kind, param, on)  — тоже; отсутствует → сами зовём onParam. */
export function makeMixCtx({ item, kind, liveCtx, onParam, onToggle, onAction, onActionState, onActionDisabled, meterOf, onIsGroupMuted }) {
  const zone = kind;                          // z.kind: channels|subgroup|…
  const ekind = entityKindOfZone(kind);       // strip|bus|aux|fx|master
  const key = `${zone}:${item.id}`;
  let c = liveCtx.get(key);
  if (c) { c.item = item; return c; }
  const K = KIND[ekind] || KIND.strip;
  c = {
    item,
    scope: 'template',
    zone,
    color: item.color,
    kind: ekind,
    title: () => c.item.name,
    titleColor: () => c.item.color,
    value: (p) => p === 'pan' ? (c.item.pan ?? 0) : c.item.value,
    set: (p, v) => {
      if (p === 'pan') c.item.pan = v; else if (p === 'faderDb') c.item.value = v;
      onParam?.(c.item, zone, p === 'faderDb' ? K.gainKey : p, v);
    },
    state: (p) => {
      // Кнопки-действия мастера (PLAY/REC): состояние спрашиваем у хоста.
      if (p === 'player_play' || p === 'rec_toggle') return !!onActionState?.(p);
      // Мастер называет флаги по-своему: в модели это emergency/limiter.
      if (ekind === 'master') {
        if (p === 'emergency' || p === 'mute') return !!c.item.emergency;
        if (p === 'limiter') return (c.item.limiter ?? 0) > 0;
        return false;
      }
      // MUTEGROUP: участник заглушённой группы выглядит и жмётся как MUTE
      // (реально глушит движок по маске группы: master.muteGroupMask).
      if (p === 'mute' && c.item.muteGroup >= 0 && onIsGroupMuted) {
        if (onIsGroupMuted(c.item.muteGroup)) return true;
      }
      return !!c.item[p];
    },
    toggle: (p, on) => {
      if (onToggle) { onToggle(c.item, zone, p, on); return; }
      if (ekind === 'master') {
        if (p === 'limiter') {
          // Limiter — параметр порога, а не флаг: включён = −1 дБ (запас под
          // пиками), выключен = 0 (без лимитера, см. Plan::run).
          c.item.limiter = on ? -1 : 0;
          onParam?.(c.item, zone, 'limiter', c.item.limiter);
          return;
        }
        c.item.emergency = on;
        onParam?.(c.item, zone, 'emergency', on ? 1 : 0);
        return;
      }
      c.item[p] = on;
      onParam?.(c.item, zone, p, on ? 1 : 0);
    },
    level:  () => meterOf?.(c.item, 'mono') ?? 0,
    levelL: () => meterOf?.(c.item, 'L') ?? 0,
    levelR: () => meterOf?.(c.item, 'R') ?? 0,
    // Кнопки-действия (PLAY/REC мастера): вызов внешнего обработчика.
    action: (name, btn) => onAction?.(c.item, zone, name, btn),
    // Кнопка недоступна (серая) — спрашиваем у хоста (PLAY без трека,
    // REC без выбранных источников).
    disabled: (name) => !!onActionDisabled?.(name),
  };
  liveCtx.set(key, c);
  return c;
}
