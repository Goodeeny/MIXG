/* ==========================================================================
   MIX.G — UI нативного EQ8 (как в livemixer).

   График АЧХ (лог 20 Гц…20 кГц, ±30 дБ), спектр pre/post, 8 полос + 9-я
   динамическая (полоса с гейтом). Панель выбранной полосы: тип, порядок,
   Freq/Gain/Q, у динамики — параметры динамики и источник ключа.

   Работает на УНИВЕРСАЛЬНОМ протоколе слота (как CLAP):
     params: [{index,id,name,min,max,def,value,log,unit}]
     setParam(index, value) → /api/slot/param
     meters: [grDb]  → /api/slot/meters
   ========================================================================== */

import { api } from './api-client.js';
import { el, makeKnob, startSlotMeters, startSpectrum, canvasDpr, engineSampleRate, KNOB_SIZE, rtaScale } from './native-controls.js';
import { attachEqGestures } from './eq-gestures.js';
import { bandMagDb } from './eq-band-curves.js';

// id полей полосы (совпадают с EQ8.h eq8param)
const B = { FREQ: 0, GAIN: 1, Q: 2, TYPE: 3, ENABLED: 4, ORDER: 5 };
const STRIDE = 6, NBANDS = 8, DYN = 48;
// Поля динамики (id 48..58)
const D = { FREQ: 0, GAIN: 1, Q: 2, ENABLED: 3, THR: 4, RATIO: 5, ATK: 6, REL: 7,
            RANGE: 8, MODE: 9, HOLD: 10, TYPE: 11 };

const TYPES = [
  [0, 'Peak'], [1, 'Low Shelf'], [2, 'High Shelf'],
  [3, 'Low Cut'], [4, 'High Cut'], [5, 'Notch'], [6, 'All Pass']
];
// Тип динамической полосы (совпадает с EQ8.h DynType / dynLspType).
const DYN_TYPES = [
  [0, 'Bell'], [1, 'Low Shelf'], [2, 'High Shelf'],
  [3, 'Low Cut'], [4, 'High Cut'], [5, 'Notch']
];
const TYPE_NAME = Object.fromEntries(TYPES);
// Шкала АЧХ: ±36 дБ (совпадает с диапазоном Gain в движке — ±36 дБ).
const F = { fMin: 20, fMax: 20000, dbMin: -36, dbMax: 36 };
// Палитра полос (совпадает с LSP EQ): каждая полоса своим цветом.
const BAND_COLORS = ['#ff5d5d', '#ff9f43', '#ffd93b', '#7ed957', '#3ddc84', '#3ddcba',
  '#33c9ff', '#4f9bff', '#6f7dff', '#a86bff', '#d86bff', '#ff6bd0',
  '#ff6ba4', '#ff8a6b', '#c0a080', '#8b909a'];

/* ---------- Коэффициенты и АЧХ (те же RBJ, что в DSP) ---------- */
function bandCoeffs(type, sr, freq, gainDb, q) {
  const PI = Math.PI;
  freq = Math.max(10, Math.min(freq, sr * 0.49));
  q = Math.max(0.05, q);
  const A = Math.pow(10, gainDb / 40);
  const w0 = 2 * PI * freq / sr, cw = Math.cos(w0), sw = Math.sin(w0);
  const alpha = sw / (2 * q);
  let b0, b1, b2, a0, a1, a2;
  switch (type) {
    case 1: { const sq = 2 * Math.sqrt(A) * alpha;
      a0 = (A+1)+(A-1)*cw+sq; a1 = -2*((A-1)+(A+1)*cw); a2 = (A+1)+(A-1)*cw-sq;
      b0 = A*((A+1)-(A-1)*cw+sq); b1 = 2*A*((A-1)-(A+1)*cw); b2 = A*((A+1)-(A-1)*cw-sq); } break;
    case 2: { const sq = 2 * Math.sqrt(A) * alpha;
      a0 = (A+1)-(A-1)*cw+sq; a1 = 2*((A-1)-(A+1)*cw); a2 = (A+1)-(A-1)*cw-sq;
      b0 = A*((A+1)+(A-1)*cw+sq); b1 = -2*A*((A-1)+(A+1)*cw); b2 = A*((A+1)+(A-1)*cw-sq); } break;
    case 3: a0 = 1+alpha; a1 = -2*cw; a2 = 1-alpha; b0 = (1+cw)*0.5; b1 = -(1+cw); b2 = (1+cw)*0.5; break;
    case 4: a0 = 1+alpha; a1 = -2*cw; a2 = 1-alpha; b0 = (1-cw)*0.5; b1 = 1-cw; b2 = (1-cw)*0.5; break;
    case 5: a0 = 1+alpha; a1 = -2*cw; a2 = 1-alpha; b0 = 1; b1 = -2*cw; b2 = 1; break;
    case 6: a0 = 1+alpha; a1 = -2*cw; a2 = 1-alpha; b0 = 1-alpha; b1 = -2*cw; b2 = 1+alpha; break;
    default: a0 = 1+alpha/A; a1 = -2*cw; a2 = 1-alpha/A; b0 = 1+alpha*A; b1 = -2*cw; b2 = 1-alpha*A;
  }
  return { b0: b0/a0, b1: b1/a0, b2: b2/a0, a1: a1/a0, a2: a2/a0 };
}
function firstOrder(type, sr, freq) {
  const PI = Math.PI;
  freq = Math.max(10, Math.min(freq, sr * 0.49));
  const w0 = 2 * PI * freq / sr, K = Math.sin(w0) / (1 + Math.cos(w0));
  const a0 = 1 + K;
  if (type === 3) return { b0: 1/a0, b1: -1/a0, b2: 0, a1: (K-1)/a0, a2: 0 };
  return { b0: K/a0, b1: K/a0, b2: 0, a1: (K-1)/a0, a2: 0 };
}
function magDb(c, sr, f) {
  const w = 2 * Math.PI * f / sr, cw = Math.cos(w), sw = Math.sin(w);
  const c2 = Math.cos(2*w), s2 = Math.sin(2*w);
  const nr = c.b0 + c.b1*cw + c.b2*c2, ni = c.b1*sw + c.b2*s2;
  const dr = 1 + c.a1*cw + c.a2*c2, di = c.a1*sw + c.a2*s2;
  return 20 * Math.log10((Math.hypot(nr, ni) + 1e-12) / (Math.hypot(dr, di) + 1e-12));
}

// Каскад полосы HP/LP по порядку (тот же, что в DSP EQ8.cpp):
// 0 = 12 dB/oct, 1 = 18, 2 = 24, 3 = 36 dB/oct (Butterworth 6-го порядка).
function cutOrderCoefs(ty, sr, freq, gain, q, ord) {
  const out = [bandCoeffs(ty, sr, freq, gain, q)];
  if (ord === 1) out.push(firstOrder(ty, sr, freq));
  else if (ord === 2) out.push(bandCoeffs(ty, sr, freq, gain, 0.5412));
  else if (ord >= 3) {
    out.push(bandCoeffs(ty, sr, freq, gain, 0.5176));
    out.push(bandCoeffs(ty, sr, freq, gain, 1.9319));
  }
  return out;
}

/**
 * Карточка EQ8.
 * @param {object} opts
 *   params: [{index,min,max,def,value,log,unit,name}]
 *   setParam(index, value), onBypass(on), bypass
 *   kind, ch, slotIdx — для метов
 *   host — элемент, по выходу из DOM останавливаем метры
 */
export function renderEq8({ params, setParam, onBypass, bypass, kind, ch, slotIdx, host,
                          sc = null, scSources = null, onSidechain = null }) {
  const v = (i) => { const p = params[i]; return p ? (Number.isFinite(p.value) ? p.value : (p.def ?? 0)) : 0; };
  const prm = (i) => params[i] || { min: 0, max: 1, def: 0, value: 0 };
  const card = el('div', 'slot-card native eq8' + (bypass ? ' bypassed' : ''));

  // --- шапка ---
  const head = el('div', 'slot-head');
  head.append(el('span', 'slot-name', 'EQ8'), el('span', 'slot-tag', 'native'));
  const bypassBtn = el('button', 'slot-bypass' + (bypass ? ' on' : ''), 'BYPASS');
  bypassBtn.addEventListener('click', () => onBypass?.(!card.classList.contains('bypassed')));
  head.append(bypassBtn);
  card.append(head);

  // --- отправка параметра в движок ---
  //
  // Раньше setParam шёл через per-knob onChange напрямую. При
  // pointermove по графику (перетаскивание полосы) — 60…200 запросов/с
  // с «рваным» набором соседних значений; хост/движок не успевает, и
  // главное — движок на каждый запрос пишет значение в модель целиком.
  // Отсюда — эффект «ручка не отпускает», дергается.
  //
  // Делаем локальную шину: последнее значение на параметр + один
  // in-flight запрос. Пока он летит, остальные складываются в
  // next и отправляются по завершении (conflation-by-key), то есть в
  // секунду уходит не больше, чем выдерживает HTTP-цикл, а визуально
  // ручка остаётся плавной (params[i].value пишется сразу).
  const inflight = new Map();   // idx → Promise
  const pending  = new Map();   // idx → последнее ожидающее значение
  const coalesce = (idx, value) => {
    if (inflight.has(idx)) { pending.set(idx, value); return; }
    const fire = (v) => {
      const pr = Promise.resolve(setParam(idx, v)).catch(() => {}).finally(() => {
        inflight.delete(idx);
        if (pending.has(idx)) {
          const nv = pending.get(idx); pending.delete(idx);
          fire(nv);
        }
      });
      inflight.set(idx, pr);
    };
    fire(value);
  };

  // --- инструменты над графиком (RTA on/off) ---
  const graphBar = el('div', 'eq-graphbar');
  const rtaBtn = el('button', 'eq-rta-btn on', 'RTA');
  rtaBtn.title = 'Показать/скрыть живой спектр';
  graphBar.append(rtaBtn);
  card.append(graphBar);

  // --- график ---
  const graphBox = el('div', 'eq-graph');
  const cv = el('canvas', 'eq-cv');
  graphBox.append(cv);
  card.append(graphBox);

  // --- панель полосы ---
  const panel = el('div', 'eq-panel');
  card.append(panel);

  let sel = 0;               // 0..7 или 'dyn'
  // Состояние сайдчейна этого слота (из slot.sc). Живёт в замыкании карточки,
  // а не в renderPanel(): иначе при перерисовке панели (вкл/выкл, смена
  // фильтра/источника) оно сбрасывалось к устаревшему sc и поля гасли.
  const scState = {
    enabled: !!sc?.enabled,
    source: Number.isFinite(sc?.source) ? sc.source : -1,
    key_mode: sc?.key_mode ?? 0,
    key_freq: sc?.key_freq ?? 1000,
    key_q: sc?.key_q ?? 0.7,
  };
  // Реестр кнобов панели: idx параметра → кноб. Нужен, чтобы при перетаскивании
  // точки на графике кноб в панели двигался СИНХРОННО (а не только после
  // перерисовки панели на следующем касании).
  const panelKnobs = new Map();
  let grDb = 0;              // current GR динамической полосы
  let stopMeters = null;
  let stopRta = null;        // спектр мастер-выхода
  let rta = null;            // { db:[…], low, high } последний снимок
  let rtaSt = null;          // состояние относительной шкалы RTA (rtaScale)
  let rtaPrevT = 0;          // время предыдущего кадра — для dt отпускания опорного уровня

  // геометрия
  const geom = (w, h) => {
    const padL = 30, padB = 16, plotW = Math.max(10, w - padL), plotH = Math.max(10, h - padB);
    const lg = Math.log10(F.fMax / F.fMin);
    return {
      padL, padB, plotW, plotH,
      x: (f) => padL + (Math.log10(Math.max(F.fMin, f) / F.fMin) / lg) * plotW,
      y: (db) => padB + plotH - ((Math.max(F.dbMin, Math.min(F.dbMax, db)) - F.dbMin) / (F.dbMax - F.dbMin)) * plotH,
      fAt: (px) => F.fMin * Math.pow(F.fMax / F.fMin, (px - padL) / plotW),
      dbAt: (py) => F.dbMin + (padB + plotH - py) / plotH * (F.dbMax - F.dbMin),
    };
  };

  let pts = [];
  const redraw = () => {
    const { w, h, ctx } = canvasDpr(cv);
    ctx.clearRect(0, 0, w, h);
    ctx.fillStyle = '#0a0a0f'; ctx.fillRect(0, 0, w, h);
    const G = geom(w, h);
    const { padL, padB, plotW, plotH } = G;

    // сетка
    ctx.font = '10px sans-serif';
    const lblF = new Set([20,50,100,200,500,1000,2000,5000,10000,20000]);
    for (let dec = F.fMin; dec <= F.fMax; dec *= 10)
      for (let m = 1; m <= 9; ++m) {
        const f = dec * m; if (f < F.fMin || f > F.fMax) continue;
        const x = G.x(f); const major = (m === 1);
        ctx.strokeStyle = major ? '#2a2a36' : '#16161f';
        ctx.beginPath(); ctx.moveTo(x, padB); ctx.lineTo(x, padB + plotH); ctx.stroke();
        if (lblF.has(f)) { ctx.fillStyle = '#7b818c';
          ctx.fillText(f >= 1000 ? (f/1000)+'k' : String(f), x+1, h-3); }
      }
    for (const db of [-36, -24, -12, 0, 12, 24, 36]) {
      const y = G.y(db); ctx.strokeStyle = db === 0 ? '#3a3a48' : '#1e1e28';
      ctx.beginPath(); ctx.moveTo(padL, y); ctx.lineTo(w, y); ctx.stroke();
      ctx.fillStyle = '#5b606a'; ctx.fillText((db>0?'+':'')+db, 1, y-2);
    }
    ctx.strokeStyle = '#2a2a36'; ctx.strokeRect(padL+0.5, padB+0.5, plotW-1, plotH-1);

    // --- RTA (заливка под кривой) ---
    // Лог-сетка бинов совпадает с осью X (20 Гц…20 кГц). Вертикаль — ТА ЖЕ
    // dB-шкала, что у АЧХ (сетка ±24/±30 дБ): спектр приходит в абсолютных
    // дБFS, его опорный уровень (пик) ставится на +12 дБ сетки (rtaScale) —
    // тогда спад/подъём в дБ читается прямо по сетке и совпадает с кривой.
    if (rta && rta.db && rta.db.length) {
      // Спектр приходит побиново (лог-сетка). Раньше рисовали по индексам
      // с равным шагом — это вытягивало НЧ (там бинов густо) и сжимало ВЧ.
      // Теперь по НАСТОЯЩЕЙ частоте каждого бина → совпадает с АЧХ и сеткой.
      const n = rta.db.length;
      const lo = rta.low_hz || F.fMin, hi = rta.high_hz || F.fMax;
      const lgLo = Math.log(lo), lgHi = Math.log(hi);
      const nowT = performance.now();
      const dt = rtaPrevT ? Math.min(0.3, (nowT - rtaPrevT) / 1000) : 0.066;
      rtaPrevT = nowT;
      rtaSt = rtaScale(rtaSt, rta.db, { top: 12, dt });
      ctx.beginPath();
      ctx.moveTo(padL, padB + plotH);
      for (let i = 0; i < n; ++i) {
        const fShown = Math.exp(lgLo + (i / (n - 1)) * (lgHi - lgLo));
        const x = G.x(fShown);
        ctx.lineTo(x, G.y(rtaSt.map(rta.db[i])));
      }
      ctx.lineTo(padL + plotW, padB + plotH);
      ctx.closePath();
      const gr = ctx.createLinearGradient(0, padB, 0, padB + plotH);
      gr.addColorStop(0, 'rgba(79,195,247,0.34)');
      gr.addColorStop(1, 'rgba(79,195,247,0.02)');
      ctx.fillStyle = gr; ctx.fill();
      ctx.strokeStyle = 'rgba(79,195,247,0.75)'; ctx.lineWidth = 1; ctx.stroke();
    }

    const SR = engineSampleRate();
    // АЧХ 8 полос
    const coefs = [];
    for (let b = 0; b < NBANDS; ++b) {
      const base = b * STRIDE;
      if (v(base + B.ENABLED) !== 0) {
        const ty = v(base + B.TYPE)|0, f = v(base + B.FREQ) || 1000,
              g = v(base + B.GAIN) || 0, q = v(base + B.Q) || 0.7;
        const ord = v(base + B.ORDER) | 0;
        if (ty === 3 || ty === 4) {
          for (const c of cutOrderCoefs(ty, SR, f, g, q, ord)) coefs.push(c);
        } else {
          coefs.push(bandCoeffs(ty, SR, f, g, q));
        }
      }
    }
    ctx.beginPath();
    for (let px = 0; px <= plotW; px += 1) {
      const f = F.fMin * Math.pow(F.fMax / F.fMin, px / plotW);
      let db = 0; for (const c of coefs) db += magDb(c, SR, f);
      const y = G.y(db);
      px === 0 ? ctx.moveTo(padL+px, y) : ctx.lineTo(padL+px, y);
    }
    ctx.strokeStyle = '#00ff66'; ctx.lineWidth = 2; ctx.stroke();

    // динамическая полоса (пунктир, жёлтая) + текущий GR
    const dOn = v(DYN + D.ENABLED) !== 0;
    if (dOn) {
      const df = v(DYN + D.FREQ) || 2000, dg = v(DYN + D.GAIN) || 0, dq = v(DYN + D.Q) || 1;
      // Тип динамической полосы: bell / shelf / HP / LP / notch.
      // В UI-типах индексы совпадают: 0=bell,1=LS,2=HS,3=HP,4=LP,5=notch,
      // а в bandCoeffs это 0,1,2,3,4,5 — передаём как есть.
      const dty = v(DYN + D.TYPE)|0;
      const dc = bandCoeffs(dty, SR, df, dg, dq);
      // Статическая кривая полосы (пунктир).
      ctx.beginPath();
      for (let px = 0; px <= plotW; px += 1) {
        const f = F.fMin * Math.pow(F.fMax / F.fMin, px / plotW);
        const y = G.y(magDb(dc, SR, f));
        px === 0 ? ctx.moveTo(padL+px, y) : ctx.lineTo(padL+px, y);
      }
      ctx.strokeStyle = 'rgba(255,213,79,0.9)'; ctx.lineWidth = 1.5;
      ctx.setLineDash([5, 4]); ctx.stroke(); ctx.setLineDash([]);

      // ЖИВАЯ кривая: полоса с gain, уменьшенным на текущий GR.
      // Это не сдвиг линии, а ПЕРЕСЧЁТ формы полосы (тип + freq + Q) с
      // эффективным gain = dg + grDb. Для band — бел-кривая с просадкой
      // ровно по её форме/Q; для shelf/cut — сдвиг соответствующего участка.
      if (grDb < -0.05) {
        const dcl = bandCoeffs(dty, SR, df, dg + grDb, dq);
        ctx.beginPath();
        for (let px = 0; px <= plotW; ++px) {
          const f = F.fMin * Math.pow(F.fMax / F.fMin, px / plotW);
          const y = G.y(magDb(dcl, SR, f));
          px === 0 ? ctx.moveTo(padL+px, y) : ctx.lineTo(padL+px, y);
        }
        ctx.strokeStyle = '#ff6e6e'; ctx.lineWidth = 2.5; ctx.stroke();
      }

      // Кривая ФИЛЬТРА КЛЮЧА (сайдчейна): показываем ту же форму, что
      // применяет детектор в движке (EQ8.cpp updateKeyFilter):
      // 1=BP, 2=LP, 3=HP (0 — широкополосный/без фильтра — не рисуем).
      // Форма та же (RBJ, gain 0): bandMagDb(6=BP / 4=LP / 3=HP).
      // Рисуем, когда сайдчейн включён (или ключ выбран) — приглушённый циан,
      // чтобы не путать с АЧХ полос; подпись у точки максимума.
      const km = scState.key_mode | 0;
      if (scState.enabled && km >= 1 && km <= 3) {
        const kf = scState.key_freq || 1000, kq = scState.key_q || 0.7;
        const ktype = km === 1 ? 6 : km === 2 ? 4 : 3;   // BP / LP / HP
        // Нормируем кривую ключа в «видимую» высоту: она не АЧХ (±24 дБ),
        // а фильтр с 0 дБ пиком/полкой. Для BP/LP/HP — рисуем в верхней
        // четверти графика, чтобы не перепутать с полосами.
        const kTop = padB + plotH * 0.08;      // верхняя линия "0 дБ"
        const kH = plotH * 0.42;                     // высота визуализации
        const yOf = (db) => kTop + Math.max(0, Math.min(1, -db / 36)) * kH;
        ctx.beginPath();
        for (let px = 0; px <= plotW; ++px) {
          const f = F.fMin * Math.pow(F.fMax / F.fMin, px / plotW);
          const db = bandMagDb(ktype, SR, kf, 0, kq, f);
          const y = yOf(db);
          px === 0 ? ctx.moveTo(padL + px, y) : ctx.lineTo(padL + px, y);
        }
        ctx.strokeStyle = 'rgba(79,195,247,0.85)'; ctx.lineWidth = 1.5;
        ctx.setLineDash([2, 3]); ctx.stroke(); ctx.setLineDash([]);
        // Метка частоты ключа: вертикальная пунктирная линия + подпись.
        const kx = G.x(kf);
        ctx.strokeStyle = 'rgba(79,195,247,0.45)'; ctx.lineWidth = 1;
        ctx.setLineDash([3, 4]); ctx.beginPath();
        ctx.moveTo(kx, padB); ctx.lineTo(kx, padB + plotH); ctx.stroke();
        ctx.setLineDash([]);
        ctx.fillStyle = 'rgba(79,195,247,0.9)'; ctx.font = 'bold 9px ui-monospace,monospace';
        ctx.textAlign = 'left'; ctx.textBaseline = 'top';
        const kl = km === 1 ? 'KEY BP' : km === 2 ? 'KEY LP' : 'KEY HP';
        ctx.fillText(kl, Math.min(kx + 3, padL + plotW - 34), padB + 2);
        ctx.textAlign = 'start'; ctx.textBaseline = 'alphabetic';
      }
    }

    // Кривые отдельных фильтров (как в Pro-Q/LSP): тонкая линия формы
    // каждой включённой полосы в её цвете; выделенная — ярче.
    {
      const sr = engineSampleRate();
      for (let b = 0; b < NBANDS; ++b) {
        const base = b * STRIDE;
        if (v(base + B.ENABLED) === 0) continue;
        const ty = v(base + B.TYPE) | 0, f = v(base + B.FREQ) || 1000,
              g = v(base + B.GAIN) || 0, q = v(base + B.Q) || 0.7;
        const ord = v(base + B.ORDER) | 0;
        const bc = (ty === 3 || ty === 4) ? cutOrderCoefs(ty, sr, f, g, q, ord)
                                          : [bandCoeffs(ty, sr, f, g, q)];
        const col = BAND_COLORS[b % BAND_COLORS.length];
        const isSel = sel === b;
        ctx.beginPath();
        for (let px = 0; px <= plotW; px += 1) {
          const fr = F.fMin * Math.pow(F.fMax / F.fMin, px / plotW);
          let db = 0; for (const c of bc) db += magDb(c, sr, fr);
          const y = G.y(db);
          px === 0 ? ctx.moveTo(padL + px, y) : ctx.lineTo(padL + px, y);
        }
        ctx.strokeStyle = col;
        ctx.globalAlpha = isSel ? 0.95 : 0.40;
        ctx.lineWidth = isSel ? 2 : 1.2;
        ctx.stroke();
        ctx.globalAlpha = 1;
      }
    }

    // точки полос
    pts = [];
    for (let b = 0; b < NBANDS; ++b) {
      const base = b * STRIDE;
      const on = v(base + B.ENABLED) !== 0;
      const ty = v(base + B.TYPE)|0, f = v(base + B.FREQ) || 1000,
            g = v(base + B.GAIN) || 0;
      const emDb = (ty === 1 || ty === 2) ? g * 0.5 : (ty >= 3 ? 0 : g);
      const px = G.x(f), py = G.y(emDb);
      pts.push({ kind: 'band', b, x: px, y: py, on, f, ty });
      const isSel = sel === b;
      const col = BAND_COLORS[b % BAND_COLORS.length];
      ctx.beginPath(); ctx.arc(px, py, isSel ? 20 : 17, 0, 7);
      ctx.fillStyle = on ? (isSel ? col : '#1a1e26') : '#2a2d34'; ctx.fill();
      ctx.lineWidth = isSel ? 4 : 3;
      ctx.strokeStyle = on ? col : '#4a4f58'; ctx.stroke();
      ctx.font = 'bold 16px sans-serif'; ctx.textAlign = 'center'; ctx.textBaseline = 'middle';
      ctx.fillStyle = on ? (isSel ? '#000' : col) : '#6b7078';
      ctx.fillText(String(b + 1), px, py + 0.5);
    }
    // динамическая точка «D»
    {
      const on = v(DYN + D.ENABLED) !== 0;
      const f = v(DYN + D.FREQ) || 2000, g = v(DYN + D.GAIN) || 0;
      const px = G.x(f), py = G.y(g);
      pts.push({ kind: 'dyn', x: px, y: py, f, g });
      const isSel = sel === 'dyn';
      ctx.beginPath(); ctx.arc(px, py, isSel ? 22 : 18, 0, 7);
      ctx.fillStyle = on ? (isSel ? '#ffd54f' : '#4a3d10') : '#2a2d34'; ctx.fill();
      ctx.lineWidth = isSel ? 4 : 3; ctx.setLineDash([3, 2]);
      ctx.strokeStyle = on ? '#ffd54f' : '#4a4f58'; ctx.stroke(); ctx.setLineDash([]);
      ctx.font = 'bold 16px sans-serif'; ctx.textAlign = 'center'; ctx.textBaseline = 'middle';
      ctx.fillStyle = on ? (isSel ? '#000' : '#ffe9a3') : '#6b7078';
      ctx.fillText('D', px, py + 0.5);

      // GR динамической полосы — заполняющаяся вниз полоска от точки D.
      // grDb ≤ 0 (дБ подавления); высота = |grDb| в координатах графика.
      if (on && grDb < -0.05) {
        const yTop = py;                       // начало — уровень точки D
        const yBot = G.y(g + grDb);            // D опускается на величину GR
        const bw = 5, bx = px - bw / 2;
        const bh = Math.max(1, yBot - yTop);
        const grd = ctx.createLinearGradient(0, yTop, 0, yTop + bh);
        grd.addColorStop(0, 'rgba(255,110,110,0.85)');
        grd.addColorStop(1, 'rgba(255,60,60,0.45)');
        ctx.fillStyle = grd;
        ctx.fillRect(bx, yTop, bw, bh);
        // рамка полоски
        ctx.strokeStyle = 'rgba(255,90,90,0.9)'; ctx.lineWidth = 1;
        ctx.strokeRect(bx + 0.5, yTop + 0.5, bw - 1, bh - 1);
        // подпись GR под полоской
        ctx.fillStyle = '#ffb0b0'; ctx.font = 'bold 9px ui-monospace,monospace';
        ctx.textAlign = 'center'; ctx.textBaseline = 'top';
        ctx.fillText(grDb.toFixed(1), px, yTop + bh + 2);
      }
    }
    ctx.textAlign = 'start'; ctx.textBaseline = 'alphabetic';
  };

  // --- панель выбранной полосы ---
  const renderPanel = () => {
    panel.innerHTML = '';
    panelKnobs.clear();
    const isDyn = sel === 'dyn';
    const base = isDyn ? DYN : sel * STRIDE;

    // Состояние сайдчейна (scState — общее для карточки, см. выше).
    // Меняется через onSidechain (API /api/slot/sidechain).
    // Послать состояние ключа в движок (структурное → пересборка).
    // Ключ: OFF — enabled=false; SELF — enabled=true, source=-1 (свой сигнал);
    // внешний — enabled=true, source >= 0 (канал/шина в том же домене).
    const pushSc = () => {
      if (!onSidechain) return;
      onSidechain({ kind, ch, slot: slotIdx, enabled: scState.enabled,
        source: scState.enabled ? scState.source : -1,
        key_mode: scState.key_mode, key_freq: scState.key_freq, key_q: scState.key_q });
    };
    const fireSc = (enabled, source) => {
      scState.enabled = enabled; scState.source = enabled ? source : -1;
      pushSc();
    };

    const top = el('div', 'eq-panel-top');
    // ON
    const on = el('label', 'eq-chk');
    const onCb = el('input'); onCb.type = 'checkbox';
    const dynIdx = base + (isDyn ? D.ENABLED : B.ENABLED);
    onCb.checked = v(dynIdx) !== 0;
    onCb.addEventListener('change', () => {
      const onNow = onCb.checked ? 1 : 0;
      coalesce(dynIdx, onNow); if (params[dynIdx]) params[dynIdx].value = onNow; redraw();
      // Динамическая полоса включена → ключ используется как выбран
      // (SELF по умолчанию / выбранный канал / OFF — остаётся OFF).
      if (isDyn && onSidechain) {
        if (onNow && scState.enabled) fireSc(true, scState.source);
        redraw();
        renderPanel();  // перерисовать (enable source/filter поля)
      }
    });
    on.append(onCb, document.createTextNode('ON')); top.append(on);

    // Тип
    top.append(el('span', 'eq-lbl', 'Тип'));
    if (isDyn) {
      // У динамической полосы свой набор (bell/shelf/HP/LP/notch) —
      // это параметр 59, переключает FILTER-каскад внутри LSP DynBand.
      const dtySel = el('select', 'eq-select');
      for (const [t, n] of DYN_TYPES) {
        const o = el('option', null, n); o.value = String(t); dtySel.appendChild(o);
      }
      dtySel.value = String(v(DYN + D.TYPE)|0);
      dtySel.addEventListener('change', () => {
        coalesce(DYN + D.TYPE, Number(dtySel.value));
        if (params[DYN + D.TYPE]) params[DYN + D.TYPE].value = Number(dtySel.value);
        redraw();
      });
      top.append(dtySel);
    }
    const tySel = el('select', 'eq-select');
    for (const [t, n] of TYPES) { const o = el('option', null, n); o.value = String(t); tySel.appendChild(o); }
    const tyVal = v(base + B.TYPE)|0;
    tySel.value = String(tyVal);
    tySel.disabled = isDyn;
    if (!isDyn) top.append(tySel);
    tySel.addEventListener('change', () => { coalesce(base + B.TYPE, Number(tySel.value)); if (params[base + B.TYPE]) params[base + B.TYPE].value = Number(tySel.value); renderPanel(); redraw(); });

    // Порядок (только cut)
    if (!isDyn && (tyVal === 3 || tyVal === 4)) {
      top.append(el('span', 'eq-lbl', 'Порядок'));
      const ordSel = el('select', 'eq-select');
      [[0,'12 dB/oct'],[1,'18 dB/oct'],[2,'24 dB/oct'],[3,'36 dB/oct']].forEach(([o, n]) => {
        const op = el('option', null, n); op.value = String(o); ordSel.appendChild(op); });
      ordSel.value = String(v(base + B.ORDER)|0);
      ordSel.addEventListener('change', () => { coalesce(base + B.ORDER, Number(ordSel.value)); if (params[base + B.ORDER]) params[base + B.ORDER].value = Number(ordSel.value); redraw(); });
      top.append(ordSel);
    }
    panel.append(top);

    // Группа: заголовок + кнобы (сенсор: крупные 60px).
    const group = (title) => {
      const g = el('div', 'eq-group');
      g.append(el('div', 'eq-group-title', title));
      const row = el('div', 'eq-knobs');
      g.append(row);
      return { g, row };
    };
    const mkIn = (row, idx, label, noGain) => {
      const p = prm(idx);
      const k = makeKnob({
        min: p.min, max: p.max, value: v(idx), label, unit: p.unit || '',
        log: !!p.log, size: KNOB_SIZE,
        onChange: (x) => { coalesce(idx, x); if (params[idx]) params[idx].value = x; redraw(); }
      });
      if (noGain) { k.style.opacity = '0.35'; k.style.pointerEvents = 'none'; }
      panelKnobs.set(idx, k);
      row.appendChild(k);
      return k;
    };

    // --- Группа «Полоса» / «Динамическая полоса»: Freq/Gain/Q ---
    const gBand = group(isDyn ? 'Динамическая полоса' : `Полоса ${(sel|0) + 1}`);
    mkIn(gBand.row, base + (isDyn ? D.FREQ : B.FREQ), 'Freq');
    mkIn(gBand.row, base + (isDyn ? D.GAIN : B.GAIN), 'Gain');
    mkIn(gBand.row, base + (isDyn ? D.Q : B.Q), 'Q');
    panel.append(gBand.g);

    if (isDyn) {
      // --- Группа «Динамика»: Thr/Ratio/Atk/Rel/Range/Hold ---
      const gDyn = group('Динамика');
      [['Thr', D.THR], ['Ratio', D.RATIO], ['Atk', D.ATK], ['Rel', D.REL],
       ['Range', D.RANGE], ['Hold', D.HOLD]].forEach(([lbl, fld]) => mkIn(gDyn.row, DYN + fld, lbl));
      panel.append(gDyn.g);

      // --- Группа «Сайдчейн (ключ)»: источник/фильтр + Freq/Q ---
      if (kind === 'strip' || kind === 'bus') {
        const dynOn = v(DYN + D.ENABLED) !== 0;
        const gSc = group('Сайдчейн (ключ)');

        const srcSel = el('select', 'eq-select');
        // OFF / SELF — ключ «выключен» / «свой сигнал» (раньше были только
        // другие каналы — при наличии соседних каналов SELF был недоступен).
        { const o = el('option', null, 'OFF (выкл.)'); o.value = 'off'; srcSel.appendChild(o); }
        { const o = el('option', null, 'SELF (свой сигнал)'); o.value = 'self'; srcSel.appendChild(o); }
        (scSources || []).forEach(s => {
          if (s.id === ch) return;
          const o = el('option', null, s.name || `${kind === 'bus' ? 'BUS' : 'CH'} ${s.id + 1}`);
          o.value = String(s.id);
          srcSel.appendChild(o);
        });
        srcSel.value = !scState.enabled ? 'off' : (scState.source < 0 ? 'self' : String(scState.source));
        if (!srcSel.value) srcSel.value = 'self';
        srcSel.disabled = !dynOn;

        const modeSel = el('select', 'eq-select');
        [['Широкополосный', 0], ['Band-pass', 1], ['Low-pass', 2], ['High-pass', 3]]
          .forEach(([n, idv]) => { const o = el('option', null, n); o.value = String(idv); if (idv === scState.key_mode) o.selected = true; modeSel.appendChild(o); });
        modeSel.disabled = !dynOn;

        const fk = makeKnob({ min: 20, max: 20000, value: scState.key_freq, log: true,
          label: 'KFreq', unit: 'Hz', size: KNOB_SIZE,
          onChange: (x) => { scState.key_freq = x; redraw(); if (dynOn && scState.enabled) pushSc(); } });
        const qk = makeKnob({ min: 0.1, max: 10, value: scState.key_q, log: true,
          label: 'KQ', unit: '', size: KNOB_SIZE,
          onChange: (x) => { scState.key_q = x; redraw(); if (dynOn && scState.enabled) pushSc(); } });
        const setKeyKnobs = () => {
          const dis = !(dynOn && scState.key_mode !== 0);
          fk.style.opacity = dis ? '0.35' : '1'; fk.style.pointerEvents = dis ? 'none' : '';
          qk.style.opacity = dis ? '0.35' : '1'; qk.style.pointerEvents = dis ? 'none' : '';
        };
        setKeyKnobs();

        srcSel.addEventListener('change', () => {
          const v = srcSel.value;
          if (v === 'off')       fireSc(false, -1);
          else if (v === 'self') fireSc(true, -1);
          else                   fireSc(true, Number(v));
        });
        modeSel.addEventListener('change', () => {
          scState.key_mode = Number(modeSel.value);
          setKeyKnobs();
          redraw();
          if (dynOn && scState.enabled) pushSc();
        });

        const rowSrc = el('label', 'eq-sc-row');
        rowSrc.append(el('span', 'eq-sc-lbl', 'Источник'), srcSel);
        const rowMode = el('label', 'eq-sc-row');
        rowMode.append(el('span', 'eq-sc-lbl', 'Фильтр'), modeSel);
        gSc.g.insertBefore(rowSrc, gSc.row);
        gSc.g.insertBefore(rowMode, gSc.row);
        gSc.row.append(fk, qk);
        panel.append(gSc.g);
      }
    }
  };

  // --- жесты на графике: выбор / перетаскивание / pinch Q / колесо Q ---
  // Поля параметров для цели (полоса 0..7 или 'dyn').
  const targetFields = (id) => {
    const isDyn = id === 'dyn';
    const base = isDyn ? DYN : id * STRIDE;
    const F_ = isDyn ? D : B;
    return { isDyn, base, F_ };
  };
  // Диапазон Q из описания параметра (для pinch/wheel).
  const qRangeOf = (id) => {
    if (id == null) return null;
    const { base, F_ } = targetFields(id);
    const p = prm(base + F_.Q);
    const value = v(base + F_.Q) || p.def || 1;
    return { id, min: p.min ?? 0.05, max: p.max ?? 20, value };
  };
  const commit = (idx, value) => {
    coalesce(idx, value);
    if (params[idx]) params[idx].value = value;
    // Синхронно двигаем кноб панели (перетаскивание точки / pinch / колесо).
    const k = panelKnobs.get(idx);
    if (k && k.setValue) k.setValue(value);
  };

  const detachGestures = attachEqGestures(cv, {
    hit: (px, py, radius) => {
      let best = null, bestD = (radius || 44) ** 2;
      for (const p of pts) {
        const d = (p.x - px) ** 2 + (p.y - py) ** 2;
        if (d < bestD) { bestD = d; best = p; }
      }
      return best ? { id: best.kind === 'dyn' ? 'dyn' : best.b } : null;
    },
    onSelect: (id) => { sel = id; renderPanel(); redraw(); },
    onDrag: (id, px, py) => {
      const G = geom(cv.clientWidth, cv.clientHeight);
      const { isDyn, base, F_ } = targetFields(id);
      const f = Math.max(F.fMin, Math.min(F.fMax, G.fAt(px)));
      commit(base + F_.FREQ, Math.round(f));
      // Усиление двигаем для Peak (0), shelf (1/2) и динамики (у неё Peak).
      // Для shelf точка на графике рисуется на g*0.5 (визуальная середина полки).
      const ty = v(base + (isDyn ? D.TYPE : B.TYPE)) | 0;
      const hasGain = isDyn || ty === 0 || ty === 1 || ty === 2;
      if (hasGain) {
        let g = G.dbAt(py);
        if (!isDyn && (ty === 1 || ty === 2)) g *= 2; // инверсия emDb = g*0.5
        g = Math.max(F.dbMin, Math.min(F.dbMax, g));
        commit(base + F_.GAIN, Math.round(g * 2) / 2);
      }
    },
    qRange: (id) => qRangeOf(id == null ? sel : id),
    onQ: (id, q) => {
      const { base, F_ } = targetFields(id);
      const r = prm(base + F_.Q);
      const nq = Math.max(r.min ?? 0.05, Math.min(r.max ?? 20, q));
      // логарифмический шаг (Q обычно в лог-шкале)
      commit(base + F_.Q, Math.round(nq * 100) / 100);
    },
    onChange: () => redraw(),
  });

  renderPanel();
  redraw();

  // живые метры → текущий GR динамической полосы (рисуем линию)
  stopMeters = startSlotMeters(kind, ch, slotIdx, host || card, (meters) => {
    const newGr = meters[0] ?? 0;
    if (Math.abs(newGr - grDb) > 0.05) { grDb = newGr; redraw(); }
  });

  // RTA — сигнал ПОСЛЕ этого эквалайзера (для канала/шины — тап слота).
  // У МАСТЕРА своего тапа нет: показываем мастер-выход (scope=master).
  const rtaTarget = (kind === 'master') ? null : { kind, ch, slot: slotIdx };
  let rtaOn = true;
  const startRta = () => {
    if (stopRta) return;
    stopRta = startSpectrum(host || card, (s) => { rta = s; redraw(); }, 66, rtaTarget);
  };
  const stopRtaNow = () => {
    if (stopRta) { stopRta(); stopRta = null; }
    rta = null;
    rtaSt = null; rtaPrevT = 0;
    if (kind !== 'master') { try { api.spectrumTap(kind, -1, -1); } catch { /* ignore */ } }
    redraw();
  };
  rtaBtn.addEventListener('click', () => {
    rtaOn = !rtaOn;
    rtaBtn.classList.toggle('on', rtaOn);
    if (rtaOn) startRta(); else stopRtaNow();
  });
  startRta();

  // Перерисовка АЧХ/RTA при ресайзе (высота графика адаптивная).
  let ro = null;
  if (typeof ResizeObserver !== 'undefined') {
    ro = new ResizeObserver(() => redraw());
    ro.observe(graphBox);
  }

  const origRemove = card.remove.bind(card);
  card.remove = () => {
    detachGestures && detachGestures();
    ro && ro.disconnect();
    stopMeters && stopMeters();
    stopRta && stopRta();
    // Закрыли эквалайзер — снимаем тап (только для канала/шины).
    if (kind !== 'master') { try { api.spectrumTap(kind, -1, -1); } catch { /* движок выключен */ } }
    origRemove();
  };
  return card;
}
