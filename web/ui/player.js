/* ==========================================================================
   MIX.G — экран многоканального плеера (в области стрипов, не модалка).
   Слева: транспорт + каналы файла (форма волны, прогресс заливает форму).
   Справа: список треков выбранного плейлиста.
   Subtop: служебные кнопки (импорт файла, плейлист: выбор/новый/удалить).

   Плеер — источник звука: канал файла k = виртуальный вход движка
   (kPlayerInBase + k, base из /api/player/status). Назначение — через
   /api/entity/update {"kind":"strip","ch":N,"input":base+k}.

   renderPlayerScreen(ctx) — строит DOM экрана в #deck.
   ctx: { api, session, toast, onChanged, requestRender }
   ========================================================================== */

import { makeKnob } from './native-controls.js';

const el = (tag, cls, html) => {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  if (html != null) e.innerHTML = html;
  return e;
};

const fmtTime = (s) => {
  if (!isFinite(s) || s < 0) s = 0;
  const m = Math.floor(s / 60), r = s % 60;
  return `${m}:${r.toFixed(1).padStart(4, '0')}`;
};

/* ---- состояние экрана (живёт между перерисовками, пока плеер открыт) ---- */
const S = {
  status: { loaded: false, playing: false, loop: false, position: 0, frames: 0, rate: 48000,
            engineRate: 48000, channels: 0, name: '', base: 1000 },
  waveform: null,        // {bins, channels, peaks:[[…]]}
  waveformFor: '',       // имя файла, для которого загружена форма
  lists: [],             // [{name,count}]
  currentList: '',       // выбранный плейлист
  tracks: [],            // [{path,title,exists}]
  selTrack: 0,
  poll: 0,
  root: null,
  api: null, ctx: null,
  drag: false,
  mapOpen: false,
  patch: { path: '', hasSaved: false, saved: null, current: null },   // патчинг каналов трека
};

// Патчинг каналов файла (int по каналам: stripId / -1 / -2), как в движке.
function patchKey(arr) {
  return JSON.stringify((arr || []).map(v => Number(v)));
}
function patchDirty() {
  const p = S.patch;
  if (!p.path || !p.current) return false;
  return !p.hasSaved || patchKey(p.saved) !== patchKey(p.current);
}

const PEAK_COLOR = 'var(--info, #4fc3f7)';
const PEAK_BG    = 'var(--edge, #2a3442)';
const WAVE_FILL  = 'var(--accent, #34d399)';

/* ---------- Форма волны: статичный слой + курсор прогресса ----------
   Как в Ardour: пик-волна — статичный слой (рисуется один раз для данного
   набора пиков и размера), а движение по треку только перерисовывает курсор
   поверх неё. Поэтому при воспроизведении/перемотке форма не «рисуется заново».
   Кэш хранится на элементе canvas: _waveKey (пики+размер+bg), _waveImg
   (offscreen-canvas со всей волной), _waveProg (последний progress). */

// Ничего не считаем по всем бинам: "версия" пиков задаётся сигнатурой
// (имя файла + число декодированных кадров) + размер + цвет.
function waveCanvasKey(W, H, dpr, version, cBg) {
  return `${W}x${H}@${dpr}|${cBg}|${version || ''}`;
}

// Нарисовать ВСЮ форму (статичный слой) в own canvas этого размера и вернуть его.
function buildWaveLayer(W, H, dpr, peaks, cBg) {
  const off = document.createElement('canvas');
  off.width = Math.round(W * dpr); off.height = Math.round(H * dpr);
  const g = off.getContext('2d');
  g.setTransform(dpr, 0, 0, dpr, 0, 0);
  const n = peaks ? peaks.length : 0;
  const mid = H / 2;
  const bw = n ? Math.max(1, W / n) : 1;
  g.fillStyle = cBg;
  for (let i = 0; i < n; ++i) {
    const h = Math.max(1, peaks[i] * (mid - 2));
    g.fillRect(i * bw, mid - h, Math.max(1, bw - 0.5), h * 2);
  }
  return off;
}

/** Отрисовать форму волны канала: статичная волна (кэш) + пройденная часть.
 *  version — сигнатура набора пиков (имя файла + decoded); отлична → пересобрать. */
function drawWave(canvas, peaks, progress, force = false, version = '') {
  const dpr = window.devicePixelRatio || 1;
  const W = canvas.clientWidth || 300, H = canvas.clientHeight || 48;
  const needResize = canvas.width !== Math.round(W * dpr) || canvas.height !== Math.round(H * dpr);
  if (needResize) { canvas.width = Math.round(W * dpr); canvas.height = Math.round(H * dpr); }
  const n = peaks ? peaks.length : 0;
  if (!n) { canvas.getContext('2d').clearRect(0, 0, W, H); canvas._waveKey = ''; return; }
  const cBg = getComputedStyle(canvas).getPropertyValue('--wave-bg').trim() || '#2a3442';
  const cFg = getComputedStyle(canvas).getPropertyValue('--wave-fg').trim() || '#4fc3f7';
  const key = waveCanvasKey(W, H, dpr, version, cBg);
  // Статичный слой пересобираем ТОЛЬКО если изменились пики/размер/цвет.
  if (force || canvas._waveKey !== key || !canvas._waveImg) {
    canvas._waveImg = buildWaveLayer(W, H, dpr, peaks, cBg);
    canvas._waveKey = key;
    canvas._waveProg = -1;   // заставим перерисовать прогресс
  }
  // Если прогресс не изменился (и не было пересборки) — не трогаем canvas.
  if (!force && canvas._waveProg === progress) return;
  canvas._waveProg = progress;

  const g = canvas.getContext('2d');
  g.setTransform(dpr, 0, 0, dpr, 0, 0);
  g.clearRect(0, 0, W, H);
  // 1) статичная волна — одним drawImage (без цикла по бинам).
  g.drawImage(canvas._waveImg, 0, 0, W, H);
  // 2) пройденная часть: та же волна, но цветом прогресса, обрезанная по X.
  const cut = Math.max(0, Math.min(1, progress)) * W;
  if (cut > 0) {
    g.save();
    g.beginPath(); g.rect(0, 0, cut, H); g.clip();
    g.fillStyle = cFg;
    const mid = H / 2;
    const bw = Math.max(1, W / n);
    const nb = Math.ceil(cut / bw);
    for (let i = 0; i < nb && i < n; ++i) {
      const h = Math.max(1, peaks[i] * (mid - 2));
      g.fillRect(i * bw, mid - h, Math.max(1, bw - 0.5), h * 2);
    }
    g.restore();
    // Курсор позиции — тонкая вертикальная черта.
    g.fillStyle = cFg;
    g.fillRect(Math.min(W - 1, cut), 0, 1, H);
  }
}

/** Отрисовать форму волны выбранного канала (с увеличивающимся масштабом). */
function renderWaveInto(canvas, peaks, progress) { drawWave(canvas, peaks, progress); }

export function renderPlayerScreen(ctx) {
  S.api = ctx.api; S.ctx = ctx;
  const root = el('div', 'pl-screen');
  S.root = root;

  // --- левая часть: транспорт + каналы ---
  const left = el('div', 'pl-left');
  const trans = el('div', 'pl-transport');
  const playBtn = el('button', 'pl-btn pl-play', '▶'); playBtn.title = 'Play / pause';
  const stopBtn = el('button', 'pl-btn', '■'); stopBtn.title = 'Stop (to start)';
  const prevBtn = el('button', 'pl-btn', '⏮'); prevBtn.title = 'Previous track';
  const nextBtn = el('button', 'pl-btn', '⏭'); nextBtn.title = 'Next track';
  const loopBtn = el('button', 'pl-btn pl-loop', 'LOOP'); loopBtn.title = 'Loop';
  const saveBtn = el('button', 'pl-btn pl-savepatch', 'SAVE PATCH');
  saveBtn.title = 'Save channel assignment for this track';
  const timeEl = el('span', 'pl-time', '0:00.0 / 0:00.0');
  trans.append(prevBtn, playBtn, stopBtn, nextBtn, loopBtn, saveBtn, timeEl);
  left.appendChild(trans);

  const fileLbl = el('div', 'pl-filelbl', 'no file selected');
  left.appendChild(fileLbl);

  const waveList = el('div', 'pl-waves');
  left.appendChild(waveList);


  // --- правая часть: плейлист ---
  const right = el('div', 'pl-right');
  const rightHead = el('div', 'pl-righthead');
  const listTitle = el('div', 'pl-listtitle', 'PLAYLIST');
  const libBtn = el('button', 'pl-smallbtn', '≡'); libBtn.title = 'Add files from library';
  const newListBtn = el('button', 'pl-smallbtn', '+'); newListBtn.title = 'New playlist';
  rightHead.append(listTitle, libBtn, newListBtn);
  right.appendChild(rightHead);
  // Панель библиотеки: файлы из каталога плеера — клик добавляет в плейлист.
  const libBox = el('div', 'pl-lib hidden');
  const libSearch = el('input', 'pl-libsearch');
  libSearch.placeholder = 'Search files…';
  const libList = el('div', 'pl-liblist');
  libBox.append(libSearch, libList);
  right.appendChild(libBox);
  const trackList = el('div', 'pl-tracks');
  right.appendChild(trackList);

  // Библиотека файлов плеера (каталог player). Клик → playlistAdd → reload.
  let libFiles = [];
  const renderLib = () => {
    libList.innerHTML = '';
    const q = (libSearch.value || '').trim().toLowerCase();
    const inPl = new Set((S.tracks || []).map(t => t.path));
    const shown = libFiles.filter(f => !q || (f.name || '').toLowerCase().includes(q));
    if (!shown.length) { libList.appendChild(el('div', 'pl-empty', 'No files')); return; }
    for (const f of shown) {
      const row = el('div', 'pl-librow' + (inPl.has(f.path) ? ' in' : ''));
      row.append(el('span', 'pl-libname', f.name), el('span', 'pl-libmark', inPl.has(f.path) ? '✓' : '+'));
      row.title = f.path;
      row.addEventListener('click', async () => {
        if (inPl.has(f.path)) return;
        try {
          if (!S.currentList) { await ctx.api.playlistCreate('default'); S.currentList = 'default'; }
          await ctx.api.playlistAdd(S.currentList, f.path, f.name);
          await loadPlaylist(S.currentList);
          await loadLists();
          renderLib();
        } catch (e) { ctx.toast?.(e?.message || String(e), true); }
      });
      libList.appendChild(row);
    }
  };
  const openLib = async () => {
    try {
      const r = await ctx.api.playerLibrary();
      libFiles = r?.files || [];
    } catch (e) { libFiles = []; }
    renderLib();
  };
  libSearch.addEventListener('input', () => renderLib());
  libBtn.addEventListener('click', async () => {
    const on = libBox.classList.toggle('hidden') === false;
    libBtn.classList.toggle('on', on);
    if (on) await openLib();
  });

  root.append(left, right);

  /* ====================== действия ====================== */
  const applyStatus = (s) => {
    if (!s) return;
    S.status = { ...S.status, ...s };
    const st = S.status;
    const dur = st.rate ? st.frames / st.rate : 0;
    const cur = st.rate ? st.position / st.rate : 0;
    timeEl.textContent = `${fmtTime(cur)} / ${fmtTime(dur)}`;
    fileLbl.textContent = st.loaded ? (st.name || '').split('/').pop() : 'no file selected';
    fileLbl.title = st.name || '';
    if (typeof window !== 'undefined') window.__mixgPlayerChannels = st.loaded ? st.channels : 0;
    updateSaveBtn();
    playBtn.textContent = st.playing ? '❚❚' : '▶';
    playBtn.classList.toggle('on', !!st.playing);
    loopBtn.classList.toggle('on', !!st.loop);
    playBtn.disabled = stopBtn.disabled = !st.loaded;
    // Выбранный трек = текущий в движке (currentIndex из статуса).
    if (typeof st.currentIndex === 'number' && st.currentIndex >= 0) S.selTrack = st.currentIndex;
    // Пока трек декодируется в память — показать прогресс загрузки.
    if (st.playlist && st.tracks > 0) {
      const rdy = st.tracksReady || 0;
      fileLbl.title = `${st.name || ''}  [${rdy}/${st.tracks} decoded]`;
      if (st.waiting) fileLbl.textContent = `${(st.name || '').split('/').pop()} — loading… (${rdy}/${st.tracks})`;
    }
    // прогресс по каналам (статичная форма берётся из кэша — перерисовывается
    // только курсор/пройденная часть; форма — только при смене пиков)
    const prog = st.frames > 0 ? st.position / st.frames : 0;
    waveList.querySelectorAll('canvas.pl-wave').forEach(cv => {
      const ch = Number(cv.dataset.ch);
      const pk = S.waveform && S.waveform.peaks ? S.waveform.peaks[ch] : null;
      drawWave(cv, pk, prog, false, S.waveformFor);
    });
  };

  const refresh = async () => {
    try { applyStatus(await ctx.api.playerStatus()); } catch (e) { /* ignore */ }
  };

  /* Патчинг текущего трека с сервера: сохранённый + текущий (из модели микшера).
     Один и тот же фильтр, что в openPatchPop (value = stripId | 'id:L' | 'id:R'). */
  const patchFromModel = (strips, base, channels) => {
    const out = new Array(Math.max(0, channels || 0)).fill(-1);
    if (!channels) return out;
    for (const s of strips) {
      const inp = s.input ?? -1;
      if (inp >= base && inp < base + channels) out[inp - base] = s.id;
      if (s.stereo) {
        const inR = (s.inputR != null && s.inputR >= 0) ? s.inputR : (inp >= 0 ? inp + 1 : -1);
        if (inR >= base && inR < base + channels) out[inR - base] = -2;
      }
    }
    return out;
  };

  const refreshPatch = async () => {
    const st = S.status;
    const strips = (ctx.session.strips || []);
    const cur = patchFromModel(strips, st.base || 1000, st.channels || 0);
    let hasSaved = false, saved = null, path = '';
    try {
      const r = await ctx.api.playerPatch();
      path = r?.path || '';
      hasSaved = !!r?.hasSaved;
      saved = hasSaved ? r.saved : null;
    } catch (e) { /* ignore */ }
    S.patch = { path, hasSaved, saved, current: cur };
    updateSaveBtn();
  };

  const updateSaveBtn = () => {
    const dirty = patchDirty();
    saveBtn.disabled = !S.status.loaded || !S.status.channels;
    saveBtn.classList.toggle('dirty', dirty && S.status.loaded);
    saveBtn.title = !S.status.loaded
      ? 'Load a track first'
      : (dirty ? 'Unsaved channel assignment — click to save' : 'Channel assignment saved for this track');
  };

  // Форма волны: при потоковом декодировании пики наполняются постепенно —
  // пока трек не дочитан (streamDone), волну перезапрашиваем (обновление
  // по мере загрузки). loadedWaveSig — сигнатура (имя|decoded) чтобы не дёргать
  // повторно без изменений.
  const loadWaveform = async (name, force = false) => {
    const sig = `${name}|${S.status.decoded || 0}`;
    if (!force && S.waveformFor === sig && S.waveform) return;
    try {
      S.waveform = await ctx.api.playerWaveform();
      S.waveformFor = sig;
    } catch (e) { S.waveform = null; }
    // Перерисовать волну сразу с новыми пиками (версия = waveformFor).
    const prog = S.status.frames > 0 ? S.status.position / S.status.frames : 0;
    waveList.querySelectorAll('canvas.pl-wave').forEach(cv => {
      const ch = Number(cv.dataset.ch);
      const pk = S.waveform && S.waveform.peaks ? S.waveform.peaks[ch] : null;
      drawWave(cv, pk, prog, true, S.waveformFor);
    });
  };

  /* Кто из каналов микшера «слушает» вход base+k.
     Возвращает {strip, side}, side = '' (моно) | 'L' | 'R' (стерео).
     Стерео-канал: L = input, R = input_r; если input_r не задан —\n     R = auto (input+1), но в списке этот вход тоже показываем как R. */
  const ownerOf = (strips, k, base) => {
    const inIdx = base + k;
    for (const s of strips) {
      if ((s.input ?? -1) === inIdx) return { strip: s, side: s.stereo ? 'L' : '' };
    }
    for (const s of strips) {
      if (!s.stereo) continue;
      const inR = (s.inputR != null && s.inputR >= 0) ? s.inputR : ((s.input ?? -1) >= 0 ? s.input + 1 : -1);
      if (inR === inIdx) return { strip: s, side: 'R' };
    }
    return null;
  };

  /* Опции выбора для списка: моно — один пункт, стерео — два (L и R). */
  const mapOptions = (strips) => {
    const out = [];
    for (const s of strips) {
      const nm = s.name || `CH ${(s.id ?? 0) + 1}`;
      if (!s.stereo) { out.push({ value: String(s.id), label: nm, strip: s, side: '' }); continue; }
      out.push({ value: `${s.id}:L`, label: `${nm} L`, strip: s, side: 'L' });
      out.push({ value: `${s.id}:R`, label: `${nm} R`, strip: s, side: 'R' });
    }
    return out;
  };

  /* Микшер каналов файла: локальная копия {gain,mute,solo} по каналам (из статуса
     движка; обновляется ответом /api/player/channel). */
  const mixOf = (k) => {
    const m = (S.status.mix || [])[k];
    return { gain: m && Number.isFinite(m.gain) ? m.gain : 1,
             mute: !!(m && m.mute), solo: !!(m && m.solo) };
  };
  const dBof = (lin) => (lin <= 1e-4 ? -60 : 20 * Math.log10(lin));
  const linOf = (db) => (db <= -60 ? 0 : Math.pow(10, db / 20));

  const renderChannels = () => {
    waveList.innerHTML = '';
    const st = S.status;
    if (!st.loaded) {
      waveList.appendChild(el('div', 'pl-empty', 'Load a multichannel file (IMPORT FILE button above or a track from the playlist on the right).'));
      return;
    }
    const strips = (ctx.session.strips || []);
    const base = st.base || 1000;
    const prog = st.frames > 0 ? st.position / st.frames : 0;
    for (let k = 0; k < st.channels; ++k) {
      const row = el('div', 'pl-chan');
      // кто из микшерных каналов назначен на это канал файла
      const own = ownerOf(strips, k, base);
      const owner = own ? own.strip : null;

      // Микшер канала: кноб громкости (dB, -60…+12), MUTE, SOLO.
      const mix = mixOf(k);
      // 1) кноб громкости | 2) MUTE/SOLO друг над другом | 3) название
      //    запатченного канала | 4) волна — в одну строку.
      const gainKnob = makeKnob({
        min: -60, max: 12, value: dBof(mix.gain), label: '', unit: 'dB',
        size: 56, pixelsForFull: 140,
        format: (x) => (x <= -60 ? '-inf' : (x > 0 ? '+' : '') + x.toFixed(1)),
        onChange: async (db) => {
          try {
            const r = await ctx.api.playerChannel({ ch: k, gain_db: db });
            if (r && r.mix) S.status.mix = r.mix;
          } catch (e) { /* ignore */ }
        },
      });
      const muteBtn = el('button', 'pl-cbtn pl-cmute' + (mix.mute ? ' on' : ''), 'MUTE');
      muteBtn.title = 'Mute file channel';
      muteBtn.addEventListener('click', async () => {
        const cur = mixOf(k);
        try {
          const r = await ctx.api.playerChannel({ ch: k, mute: !cur.mute });
          if (r && r.mix) S.status.mix = r.mix;
          muteBtn.classList.toggle('on', !cur.mute);
        } catch (e) { ctx.toast?.(e?.message || String(e), true); }
      });
      const soloBtn = el('button', 'pl-cbtn pl-csolo' + (mix.solo ? ' on' : ''), 'SOLO');
      soloBtn.title = 'Solo file channel (others are muted)';
      soloBtn.addEventListener('click', async () => {
        const cur = mixOf(k);
        try {
          const r = await ctx.api.playerChannel({ ch: k, solo: !cur.solo });
          if (r && r.mix) S.status.mix = r.mix;
          soloBtn.classList.toggle('on', !cur.solo);
          const anySolo = (S.status.mix || []).some(x => x && x.solo);
          waveList.querySelectorAll('.pl-chan').forEach((r2, idx2) => {
            const mm = (S.status.mix || [])[idx2];
            r2.classList.toggle('dim', anySolo && !(mm && mm.solo));
          });
        } catch (e) { ctx.toast?.(e?.message || String(e), true); }
      });
      const msCol = el('div', 'pl-chanms');
      msCol.append(muteBtn, soloBtn);

      // Название: номер файла + запатченный канал микшера.
      const head = el('div', 'pl-chanhead');
      const chName = el('span', 'pl-chanch', `FILE ${k + 1}`);
      const to = el('span', 'pl-chanto' + (owner ? '' : ' none'), owner
        ? `${owner.name || ('CH ' + (owner.id + 1))}` + (own.side ? ` ${own.side}` : '')
        : '— not assigned —');
      head.append(chName, to);
      head.style.cursor = 'pointer';
      head.title = 'Long tap / click — assign a mixer channel';
      bindLongPress(head, () => openPatchPop(head, k), () => openPatchPop(head, k));

      const cv = el('canvas', 'pl-wave');
      cv.dataset.ch = String(k);
      cv.title = 'Click to seek';

      row.append(gainKnob, msCol, head, cv);
      waveList.appendChild(row);
    }
    applyStatus(S.status);
  };

  /* Выпадающий список патчинга: долгий тап (или клик) по названию канала →
     меню выбора канала микшера для этого канала файла. Одно на экран. */
  let patchPop = null;
  const closePatchPop = () => { if (patchPop) { patchPop.remove(); patchPop = null; } };
  document.addEventListener('pointerdown', (e) => {
    if (patchPop && !patchPop.contains(e.target)) closePatchPop();
  }, true);

  const openPatchPop = (anchor, k) => {
    closePatchPop();
    const st = S.status;
    const strips = (ctx.session.strips || []);
    if (!st.loaded || !strips.length) return;
    const base = st.base || 1000;
    const opts = mapOptions(strips);
    const own = ownerOf(strips, k, base);
    const pop = el('div', 'pl-patchpop');
    const title = el('div', 'pl-patchhead', `FILE ${k + 1} →`);
    pop.appendChild(title);
    // Пункт «не назначен».
    const mkItem = (label, sel, onPick) => {
      const b = el('button', 'pl-patchitem' + (sel ? ' on' : ''), label);
      b.addEventListener('click', async (e) => {
        e.stopPropagation();
        try { await onPick(); } catch (err) { ctx.toast?.(err?.message || String(err), true); }
        closePatchPop();
        renderChannels();
        await refreshPatch();   // кнопка SAVE PATCH: пометить «есть несохранённый патч»
      });
      pop.appendChild(b);
    };
    mkItem('— not assigned —', !own, async () => {
      if (!own) return;
      if (!own.side) {
        await ctx.api.entityUpdate({ kind: 'strip', ch: own.strip.id, input: -1 });
        own.strip.input = -1;
      } else if (own.side === 'R') {
        await ctx.api.entityUpdate({ kind: 'strip', ch: own.strip.id, input_r: -1 });
        own.strip.inputR = -1;
      } else {
        await ctx.api.entityUpdate({ kind: 'strip', ch: own.strip.id, input: -1 });
        own.strip.input = -1;
      }
      ctx.onChanged?.();
    });
    for (const op of opts) {
      const isOwn = own && own.strip.id === op.strip.id && own.side === op.side;
      mkItem(op.label, isOwn, async () => {
        // Снять старого владельца, затем назначить нового.
        if (own) {
          if (!own.side) {
            await ctx.api.entityUpdate({ kind: 'strip', ch: own.strip.id, input: -1 });
            own.strip.input = -1;
          } else if (own.side === 'R') {
            await ctx.api.entityUpdate({ kind: 'strip', ch: own.strip.id, input_r: -1 });
            own.strip.inputR = -1;
          } else {
            await ctx.api.entityUpdate({ kind: 'strip', ch: own.strip.id, input: -1 });
            own.strip.input = -1;
          }
        }
        if (op.side === 'R') {
          await ctx.api.entityUpdate({ kind: 'strip', ch: op.strip.id, input_r: base + k });
          op.strip.inputR = base + k;
        } else {
          await ctx.api.entityUpdate({ kind: 'strip', ch: op.strip.id, input: base + k });
          op.strip.input = base + k;
        }
        ctx.onChanged?.();
      });
    }
    document.body.appendChild(pop);
    // Позиционировать под якорем (если влезает — снизу, иначе сверху).
    const r = anchor.getBoundingClientRect();
    pop.style.left = Math.max(4, Math.min(window.innerWidth - pop.offsetWidth - 4, r.left)) + 'px';
    const below = r.bottom + 4 + pop.offsetHeight < window.innerHeight;
    pop.style.top = (below ? r.bottom + 4 : Math.max(4, r.top - pop.offsetHeight - 4)) + 'px';
    patchPop = pop;
  };

  // Долгий тап/удержание по названию канала → меню патчинга.
  const bindLongPress = (node, onLong, onShort) => {
    let timer = 0, longFired = false;
    const start = (e) => {
      if (e.button !== undefined && e.button !== 0) return;
      longFired = false;
      const x0 = e.clientX, y0 = e.clientY;
      timer = setTimeout(() => { longFired = true; onLong(e); }, 420);
      const cancel = () => { clearTimeout(timer); };
      node.addEventListener('pointerup', cancel, { once: true });
      node.addEventListener('pointercancel', cancel, { once: true });
      node.addEventListener('pointermove', (ev) => {
        if (Math.abs(ev.clientX - x0) > 8 || Math.abs(ev.clientY - y0) > 8) { clearTimeout(timer); }
      }, { once: true });
    };
    node.addEventListener('pointerdown', start);
    node.addEventListener('click', (e) => { if (!longFired && onShort) onShort(e); });
  };

  const renderPlaylist = () => {
    trackList.innerHTML = '';
    const cur = (typeof S.status.currentIndex === 'number') ? S.status.currentIndex : S.selTrack;
    let title = S.currentList ? `PLAYLIST: ${S.currentList}` : 'PLAYLIST (none)';
    if (S.status.playlist && S.status.tracks > 0) title += `  [${S.status.tracksReady || 0}/${S.status.tracks}]`;
    listTitle.textContent = title;
    if (!S.tracks.length) {
      trackList.appendChild(el('div', 'pl-empty', 'Playlist is empty — add files with IMPORT FILE or drag them here.'));
      return;
    }
    S.tracks.forEach((t, i) => {
      const isCur = (i === cur);
      const row = el('div', 'pl-track' + (isCur ? ' on' : '') + (t.exists === false ? ' broken' : ''));
      row.dataset.idx = String(i);
      const n = el('span', 'pl-tracknum', String(i + 1));
      // Флаг автоперехода: ▶ — переход на этот трек продолжает играть, ■ — стоп.
      const ap = el('button', 'pl-trackap' + (t.autoPlay ? ' on' : ''), t.autoPlay ? '▶' : '■');
      ap.title = t.autoPlay ? 'Auto-advance: play this track' : 'Auto-advance: stop on this track';
      ap.addEventListener('click', async (e) => {
        e.stopPropagation();
        try {
          await ctx.api.playlistSetAutoPlay(S.currentList, i, !t.autoPlay);
          t.autoPlay = !t.autoPlay;
          renderPlaylist();
        } catch (err) { ctx.toast?.(err?.message || String(err), true); }
      });
      const nameEl = el('span', 'pl-trackname', t.title || (t.path || '').split('/').pop());
      nameEl.title = t.path || '';
      const acts = el('span', 'pl-trackacts');
      // Перемещение трека по плейлисту: ↑ / ↓ (и drag строки ниже).
      const move = async (to) => {
        if (to < 0 || to >= S.tracks.length || to === i) return;
        try {
          await ctx.api.playlistMoveTrack(S.currentList, i, to);
          await loadPlaylist(S.currentList);
          S.selTrack = to;
          renderPlaylist();
        } catch (err) { ctx.toast?.(err?.message || String(err), true); }
      };
      const up = el('button', 'pl-trackmove', '↑'); up.title = 'Move up';
      up.disabled = i === 0;
      up.addEventListener('click', (e) => { e.stopPropagation(); move(i - 1); });
      const down = el('button', 'pl-trackmove', '↓'); down.title = 'Move down';
      down.disabled = i === S.tracks.length - 1;
      down.addEventListener('click', (e) => { e.stopPropagation(); move(i + 1); });
      const del = el('button', 'pl-trackdel', '×'); del.title = 'Remove from playlist';
      del.addEventListener('click', async (e) => {
        e.stopPropagation();
        try { await ctx.api.playlistRemoveTrack(S.currentList, i); await loadPlaylist(S.currentList); }
        catch (err) { ctx.toast?.(err?.message || String(err), true); }
      });
      acts.append(up, down, del);
      if (!t.exists) { const w = el('span', 'pl-trackmiss', 'missing'); w.title = 'File not found on disk'; acts.prepend(w); }
      row.append(n, ap, nameEl, acts);
      // Клик по треку — единая логика в движке (выбрать / играть / пауза).
      row.addEventListener('click', () => jumpTrack(i));
      // Drag-and-drop строки (мышь/палец): длинное нажатие — тянуть, отпустил на другой строке — перенести.
      bindTrackDrag(row, i);
      trackList.appendChild(row);
    });
    trackList.querySelector('.pl-track.on')?.scrollIntoView({ block: 'nearest' });
  };

  // Перетаскивание строки трека: pointerdown → удержание 250 мс или сдвиг 8 px —
  // старт drag; целевая строка под пальцем/курсором подсвечивается; drop → move_track.
  function bindTrackDrag(row, idx) {
    row.addEventListener('pointerdown', (e) => {
      if (e.target.closest('button')) return;   // кнопки ↑ ↓ × — не тянуть
      if (e.button !== 0) return;
      const x0 = e.clientX, y0 = e.clientY;
      let dragging = false, timer = 0;
      let targetIdx = idx;
      const rows = () => [...trackList.querySelectorAll('.pl-track')];
      const start = () => {
        dragging = true;
        row.classList.add('dragging');
        document.body.classList.add('pl-dragging');
        try { row.setPointerCapture(e.pointerId); } catch { /* старые WebView */ }
      };
      timer = setTimeout(start, 220);
      const move = (ev) => {
        if (!dragging) {
          if (Math.abs(ev.clientY - y0) > 8 || Math.abs(ev.clientX - x0) > 8) { clearTimeout(timer); start(); }
          else return;
        }
        ev.preventDefault();
        // Какая строка под указателем (по вертикали).
        let best = idx, bestDist = Infinity;
        for (const r of rows()) {
          const rr = r.getBoundingClientRect();
          if (ev.clientY >= rr.top && ev.clientY <= rr.bottom) { best = Number(r.dataset.idx); break; }
          const d = Math.abs(ev.clientY - (rr.top + rr.bottom) / 2);
          if (d < bestDist) { bestDist = d; best = Number(r.dataset.idx); }
        }
        targetIdx = best;
        rows().forEach(r => r.classList.toggle('drop', Number(r.dataset.idx) === best && best !== idx));
      };
      const end = async (ev) => {
        clearTimeout(timer);
        row.removeEventListener('pointermove', move);
        row.removeEventListener('pointerup', end);
        row.removeEventListener('pointercancel', end);
        if (!dragging) return;
        dragging = false;
        row.classList.remove('dragging');
        document.body.classList.remove('pl-dragging');
        rows().forEach(r => r.classList.remove('drop'));
        if (targetIdx === idx) return;
        try {
          await ctx.api.playlistMoveTrack(S.currentList, idx, targetIdx);
          await loadPlaylist(S.currentList);
          S.selTrack = targetIdx;
          renderPlaylist();
        } catch (err) { ctx.toast?.(err?.message || String(err), true); }
      };
      row.addEventListener('pointermove', move);
      row.addEventListener('pointerup', end);
      row.addEventListener('pointercancel', end);
    });
  }

  // afterStatus — применить новый статус движка: форма волны, каналы, список.
  // Важно: сначала обновить модель сессии (ctx.onChanged → refreshState), ибо
  // патчинг каналов и имена стрипов читаются из ctx.session.strips; иначе
  // renderChannels/refreshPatch рисуют/сравнивают ПРЕДЫДУЩИЙ трек.
  const afterStatus = async (st, forceWave = false) => {
    if (st) applyStatus(st);
    const stx = S.status;
    if (stx.loaded && stx.name) {
      if (forceWave) S.waveformFor = '';
      await loadWaveform(stx.name, forceWave);
    }
    await ctx.onChanged?.();          // дождаться свежих session.strips (патчинг!)
    renderChannels(); renderPlaylist();
    await refreshPatch();
  };

  // JUMP_TO: клик по треку (единая логика в движке: выбор/игра/пауза).
  const jumpTrack = async (i) => {
    if (!S.currentList || i < 0 || i >= S.tracks.length) return;
    try {
      const st = await ctx.api.playerJump(i);
      await afterStatus(st);
    } catch (e) { ctx.toast?.(e?.message || String(e), true); }
  };

  // Выбрать трек и СРАЗУ играть (import/двойной клик): два JUMP_TO (1-й —
  // выбор, 2-й — игра с начала) — та же единая логика.
  const playTrack = async (i) => {
    const idx = i ?? S.selTrack;
    if (!S.currentList || idx < 0 || idx >= S.tracks.length) return;
    await jumpTrack(idx);
    if (!S.status.playing) await jumpTrack(idx);
  };

  const loadPlaylist = async (name) => {
    try {
      const g = await ctx.api.playlistGet(name);
      S.currentList = name || '';
      S.tracks = g?.tracks || [];
      S.selTrack = Math.min(S.selTrack, Math.max(0, S.tracks.length - 1));
    } catch (e) { S.tracks = []; }
    renderPlaylist();
  };

  const loadLists = async () => {
    try {
      const r = await ctx.api.playlistList();
      S.lists = r?.items || [];
      S.currentList = r?.current || S.currentList || '';
      if (S.currentList) await loadPlaylist(S.currentList);
      else { S.tracks = []; renderPlaylist(); }
      // Движок в нём не крутит плейлист? Выбрать текущий — загрузит все треки в память.
      if (S.currentList && !S.status.playlist) {
        try {
          const rs = await ctx.api.playlistSelect(S.currentList);
          if (rs?.status) applyStatus(rs.status);
        } catch (e) { /* ignore */ }
      }
      ctx.onSubtop?.();
    } catch (e) { /* ignore */ }
  };

  /* ====================== кнопки ====================== */
  playBtn.addEventListener('click', async () => {
    try { applyStatus(S.status.playing ? await ctx.api.playerPause() : await ctx.api.playerPlay()); }
    catch (e) { ctx.toast?.(e?.message || String(e), true); }
  });
  stopBtn.addEventListener('click', async () => {
    try { applyStatus(await ctx.api.playerStop()); } catch (e) { ctx.toast?.(e?.message || String(e), true); }
  });
  prevBtn.addEventListener('click', async () => {
    try { await afterStatus(await ctx.api.playerPrev()); } catch (e) { ctx.toast?.(e?.message || String(e), true); }
  });
  nextBtn.addEventListener('click', async () => {
    try { await afterStatus(await ctx.api.playerNext()); } catch (e) { ctx.toast?.(e?.message || String(e), true); }
  });
  loopBtn.addEventListener('click', async () => {
    try { applyStatus(await ctx.api.playerLoop(!S.status.loop)); } catch (e) { ctx.toast?.(e?.message || String(e), true); }
  });
  saveBtn.addEventListener('click', async () => {
    if (!S.status.loaded) return;
    try {
      await refreshPatch();                      // взять актуальный текущий патчинг
      const r = await ctx.api.playerPatchSave();
      S.patch.hasSaved = true;
      S.patch.saved = r?.saved || S.patch.current;
      updateSaveBtn();
      ctx.toast?.('Patch saved for track');
    } catch (e) { ctx.toast?.(e?.message || String(e), true); }
  });
  newListBtn.addEventListener('click', async () => {
    const nm = prompt('New playlist name:', 'playlist ' + (S.lists.length + 1));
    if (!nm || !nm.trim()) return;
    try {
      await ctx.api.playlistCreate(nm.trim());
      await ctx.api.playlistSelect(nm.trim());
      await loadLists();
      ctx.requestRender?.();
    } catch (e) { ctx.toast?.(e?.message || String(e), true); }
  });

  // --- drag: seek по форме волны (клик по волне ставит позицию) ---
  const seekFromCanvas = async (cv, e) => {
    const st = S.status;
    if (!st.frames) return;
    const r = cv.getBoundingClientRect();
    const f = Math.max(0, Math.min(1, (e.clientX - r.left) / r.width));
    try { applyStatus(await ctx.api.playerSeek({ frame: Math.round(f * st.frames) })); } catch { /* ignore */ }
  };
  waveList.addEventListener('click', (e) => {
    const cv = e.target.closest('canvas.pl-wave');
    if (cv && e.detail === 1 && S.status.loaded) {
      // клик по волне = seek (только если не был в режиме выбора канала)
      e.preventDefault();
      seekFromCanvas(cv, e);
    }
  });

  /* ====================== старт / опрос ====================== */
  renderChannels(); renderPlaylist();
  (async () => {
    await refresh();
    await loadWaveform(S.status.name || '');
    await loadLists();
    renderChannels();
    await refreshPatch();
    if (S.poll) clearInterval(S.poll);
    S.poll = setInterval(async () => {
      if (!document.contains(root)) { clearInterval(S.poll); S.poll = 0; return; }
      const prevName = S.status.name;
      const prevDone = S.status.streamDone;
      const prevIdx = S.status.currentIndex;
      const prevRdy = S.status.tracksReady;
      const prevCh = S.status.channels;
      const prevReady = S.status.tracksReady;
      await refresh();
      // B) Смена трека: имя или текущий индекс (даже если имя не поменялось —
      // например, два одинаковых файла или быстрый переход) → волна заново.
      const nameChanged = S.status.loaded && S.status.name && S.status.name !== prevName;
      const idxChanged = S.status.currentIndex !== prevIdx;
      if (nameChanged || idxChanged) {
        S.waveformFor = '';
        S.selTrack = (S.status.currentIndex != null && S.status.currentIndex >= 0)
          ? S.status.currentIndex : S.selTrack;
        await loadWaveform(S.status.name || '', true);
        await ctx.onChanged?.();   // свежие session.strips (патчинг трека!)
        renderChannels(); renderPlaylist();
        await refreshPatch();
      } else if (S.status.loaded && !S.status.streamDone) {
        // C) Потоковый старт в памяти: волна и прогресс растут по мере чтения.
        const dec = S.status.decoded || 0;
        if (dec !== S._lastDec || S.status.channels !== prevCh) {
          S._lastDec = dec;
          await loadWaveform(S.status.name);
          if (S.status.channels !== prevCh) renderChannels();
          applyStatus(S.status);
        }
      } else if (S.status.loaded && prevDone !== S.status.streamDone) {
        await loadWaveform(S.status.name, true);
      } else if (S.status.playlist && S.status.tracksReady !== prevRdy) {
        renderPlaylist();
      }
    }, 250);
  })();

  // Для subtop (индекс): доступ к импорту файла и выбору плейлиста.
  root._player = {
    importFile: async (file) => {
      const fd = new FormData(); fd.append('file', file, file.name);
      // Файл кладётся в каталог плеера (без загрузки в плеер) и добавляется
      // в текущий плейлист; плейлист перезагружается в память.
      const up = await ctx.api.playerUploadFile(fd);
      try {
        if (!S.currentList) {
          await ctx.api.playlistCreate('default');
          S.currentList = 'default';
        }
        const rs = await ctx.api.playlistAdd(S.currentList, up.path, file.name);
        if (rs?.status) applyStatus(rs.status);
        await loadLists();
        // новый трек — выбрать его (не играет; клик/PLAY — играть).
        const idx = S.tracks.findIndex(t => t.path === up.path);
        if (idx >= 0) { try { applyStatus(await ctx.api.playerJump(idx)); } catch { /* ignore */ } }
        ctx.onSubtop?.();
      } catch (e) { ctx.toast?.(e?.message || String(e), true); }
      S.waveformFor = '';
      await loadWaveform(S.status.name || '', true);
      renderChannels(); renderPlaylist();
      ctx.onChanged?.();
    },
    // Импорт нескольких файлов (upload → каталог плеера → в текущий плейлист).
    // Один refresh экрана в конце — без мигания между файлами.
    importFiles: async (files) => {
      try {
        if (!S.currentList) {
          await ctx.api.playlistCreate('default');
          S.currentList = 'default';
        }
        let ok = 0;
        for (const f of files) {
          const fd = new FormData(); fd.append('file', f, f.name);
          const up = await ctx.api.playerUploadFile(fd);
          await ctx.api.playlistAdd(S.currentList, up.path, f.name);
          ok++;
        }
        await loadLists();
        S.waveformFor = '';
        await loadWaveform(S.status.name || '', true);
        renderChannels(); renderPlaylist();
        ctx.onSubtop?.();
        ctx.onChanged?.();
        return ok;
      } catch (e) { throw e; }
    },
    // Добавить файл с диска (без копирования) в текущий плейлист.
    addPaths: async (paths) => {
      try {
        if (!S.currentList) {
          await ctx.api.playlistCreate('default');
          S.currentList = 'default';
        }
        let added = 0, failed = 0;
        for (const p of paths) {
          try { await ctx.api.playlistAdd(S.currentList, p); added++; }
          catch (e) { failed++; ctx.toast?.(`${(p || '').split('/').pop()}: ${e?.message || e}`, true); }
        }
        await loadLists();
        renderChannels(); renderPlaylist();
        ctx.onSubtop?.();
        if (added) ctx.toast?.(`Tracks added: ${added}` + (failed ? `, failed: ${failed}` : ''));
      } catch (e) { ctx.toast?.(e?.message || String(e), true); }
    },
    selectPlaylist: async (name) => {
      try {
        // Выбор плейлиста: движок загрузит все его треки в память (фоново),
        // выберет первый валидный, стоп.
        const rs = await ctx.api.playlistSelect(name);
        S.currentList = name;
        if (rs?.status) applyStatus(rs.status);
        await loadPlaylist(name);
        S.waveformFor = '';
        await loadWaveform(S.status.name || '', true);
        renderChannels();
        ctx.onSubtop?.();
      }
      catch (e) { ctx.toast?.(e?.message || String(e), true); }
    },
    removePlaylist: async (name) => {
      try { await ctx.api.playlistRemove(name); await loadLists(); ctx.onSubtop?.(); }
      catch (e) { ctx.toast?.(e?.message || String(e), true); }
    },
    lists: () => S.lists,
    currentList: () => S.currentList,
    refresh: () => loadLists(),
  };

  return root;
}

/** Остановить опрос плеера (при уходе с экрана). */
export function stopPlayerPolling() {
  if (S.poll) { clearInterval(S.poll); S.poll = 0; }
}
