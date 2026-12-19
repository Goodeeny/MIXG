/* ==========================================================================
   MIX.G — окно многоканального плеера (модалка).
   Загрузка файла (WAV/AIFF/FLAC/OGG) → транспорт → сетка «канал файла → CH n».

   Плеер — источник звука: канал файла k = виртуальный вход движка
   (kPlayerInBase + k, base из /api/player/status). Назначение — через
   обычный /api/entity/update {"kind":"strip","ch":N,"input":base+k}.

   Открывается кнопкой PLAYER в боковой панели: showPlayer({ api, session,
   onChanged, toast }).
   ========================================================================== */

const el = (tag, cls, html) => {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  if (html != null) e.innerHTML = html;
  return e;
};

const fmtTime = (s) => {
  if (!isFinite(s) || s < 0) s = 0;
  const m = Math.floor(s / 60), r = s - m * 60;
  return `${m}:${r.toFixed(1).padStart(4, '0')}`;
};

export function showPlayer({ api, session, onChanged, toast }) {
  // --- разметка: одна модалка, живёт до закрытия ---
  const backdrop = el('div', 'pl-backdrop');
  const dlg = el('div', 'pl-dialog');
  backdrop.appendChild(dlg);

  const head = el('div', 'pl-head');
  head.append(el('div', 'pl-title', 'Плеер'), (() => {
    const c = el('button', 'pl-close', '×'); c.title = 'Закрыть'; head._close = c; return c;
  })());
  head.appendChild(el('div', 'pl-count', ''));   // счётчик каналов/файла
  const countEl = head.querySelector('.pl-count');
  dlg.appendChild(head);

  // --- блок загрузки ---
  const loadRow = el('div', 'pl-loadrow');
  const fileBtn = el('button', 'btn-editor', 'Открыть файл…');
  const fileIn = el('input', 'pl-file'); fileIn.type = 'file'; fileIn.accept = '.wav,.aif,.aiff,.flac,.ogg,.mp3,.m4a,audio/*';
  fileIn.style.display = 'none';
  const fileLbl = el('span', 'pl-filelbl', 'файл не выбран');
  loadRow.append(fileBtn, fileIn, fileLbl);
  dlg.appendChild(loadRow);

  // --- транспорт ---
  const trans = el('div', 'pl-transport');
  const playBtn = el('button', 'pl-btn pl-play', '▶');
  playBtn.title = 'Пуск / пауза';
  const stopBtn = el('button', 'pl-btn', '■');
  stopBtn.title = 'Стоп (в начало)';
  const loopBtn = el('button', 'pl-btn pl-loop', 'LOOP');
  loopBtn.title = 'Зацикливание';
  const timeEl = el('span', 'pl-time', '0:00.0 / 0:00.0');
  trans.append(playBtn, stopBtn, loopBtn, timeEl);
  dlg.appendChild(trans);

  // --- позиция (перетаскивание) ---
  const seekWrap = el('div', 'pl-seek');
  const seek = el('input', 'pl-seekbar'); seek.type = 'range'; seek.min = '0'; seek.max = '1000'; seek.value = '0';
  seekWrap.appendChild(seek);
  dlg.appendChild(seekWrap);

  // --- сетка назначений: канал файла → CH n ---
  const mapWrap = el('div', 'pl-map');
  dlg.appendChild(mapWrap);
  const hint = el('div', 'pl-hint', 'Канал файла → канал микшера (вход = «Плеер k»).');
  dlg.appendChild(hint);

  // --- состояние ---
  let st = { loaded: false, playing: false, loop: false, position: 0, frames: 0, rate: 48000,
             engineRate: 48000, channels: 0, name: '', base: 1000 };
  let poll = 0, dragging = false;

  const close = () => {
    clearInterval(poll);
    document.removeEventListener('keydown', onKey);
    backdrop.remove();
  };
  const onKey = (e) => { if (e.key === 'Escape') { e.preventDefault(); close(); } };
  document.addEventListener('keydown', onKey);
  backdrop.addEventListener('pointerdown', (e) => { if (e.target === backdrop) close(); });
  head._close.addEventListener('click', close);

  let mapKey = null;   // какой файл/состав каналов отрисован в сетке
  const applyStatus = (s) => {
    if (!s) return;
    st = { ...st, ...s };
    // Состав сетки (загружен ли файл, сколько в нём каналов) — перерисовать.
    const key = st.loaded ? `${st.channels}:${(session.strips || []).length}` : 'none';
    if (key !== mapKey) { mapKey = key; renderMap(); }
    const dur = st.rate ? st.frames / st.rate : 0;
    const cur = st.rate ? st.position / st.rate : 0;
    timeEl.textContent = `${fmtTime(cur)} / ${fmtTime(dur)}`;
    countEl.textContent = st.loaded ? `${st.channels} кан. · ${st.rate} Гц` : '';
    fileLbl.textContent = st.loaded ? (st.name || '').split('/').pop() : 'файл не выбран';
    fileLbl.title = st.name || '';
    // Для CFG (edit-screen): сколько каналов у файла и у устройства.
    if (typeof window !== 'undefined') window.__mixgPlayerChannels = st.loaded ? st.channels : 0;
    playBtn.textContent = st.playing ? '❚❚' : '▶';
    playBtn.classList.toggle('on', !!st.playing);
    loopBtn.classList.toggle('on', !!st.loop);
    if (!dragging && st.frames > 0) seek.value = String(Math.round((st.position / st.frames) * 1000));
    else if (st.frames <= 0) seek.value = '0';
    playBtn.disabled = stopBtn.disabled = !st.loaded;
  };

  const refresh = async () => {
    try { applyStatus(await api.playerStatus()); } catch (e) { /* движок недоступен */ }
  };

  const renderMap = () => {
    mapWrap.innerHTML = '';
    const strips = (session.strips || []);
    const nch = st.loaded ? st.channels : 0;
    if (!st.loaded) {
      mapWrap.appendChild(el('div', 'pl-empty', 'Загрузите многоканальный файл — затем назначьте его каналы каналам микшера.'));
      return;
    }
    if (!strips.length) {
      mapWrap.appendChild(el('div', 'pl-empty', 'Нет каналов в микшере — добавьте в SETTINGS → CFG.'));
      return;
    }
    const base = st.base || 1000;
    const grid = el('div', 'pl-mapgrid');
    const hdr = el('div', 'pl-maprow pl-maphead');
    hdr.append(el('span', 'pl-maph', 'Канал файла'), el('span', 'pl-maph', '→ канал микшера'));
    grid.appendChild(hdr);
    for (let k = 0; k < nch; ++k) {
      const row = el('div', 'pl-maprow');
      row.append(el('span', 'pl-mapch', `Файл ${k + 1}`));
      const sel = el('select', 'cfg-select pl-mapsel');
      const none = el('option', null, '— не назначен —'); none.value = '-1'; sel.appendChild(none);
      let owner = null;
      for (const s of strips) {
        const o = el('option', null, s.name || `CH ${(s.id ?? 0) + 1}`);
        o.value = String(s.id);
        // Назначен именно этот канал файла (учитываем соседний канал стерео-пары).
        const inp = s.input ?? -1;
        const isOwner = inp === base + k;
        if (isOwner) { o.selected = true; owner = s; }
        sel.appendChild(o);
      }
      sel.addEventListener('change', async () => {
        const chId = Number(sel.value);
        // Снять прошлое назначение у канала-владельца этого входа.
        try {
          if (owner && owner.id !== chId) {
            await api.entityUpdate({ kind: 'strip', ch: owner.id, input: -1 });
            owner.input = -1;
          }
          if (chId >= 0) {
            const s = strips.find(x => x.id === chId);
            if (s) { await api.entityUpdate({ kind: 'strip', ch: chId, input: base + k }); s.input = base + k; }
          }
          onChanged?.();
          toast?.(chId >= 0 ? `Файл ${k + 1} → ${strips.find(x => x.id === chId)?.name || ('CH ' + (chId + 1))}` : `Файл ${k + 1} отвязан`);
        } catch (e) { toast?.(e?.message || String(e), true); }
        refresh();
        renderMap();
      });
      row.append(sel);
      grid.appendChild(row);
    }
    mapWrap.appendChild(grid);
  };

  // --- действия ---
  fileBtn.addEventListener('click', () => fileIn.click());
  fileIn.addEventListener('change', async () => {
    const f = fileIn.files && fileIn.files[0];
    if (!f) return;
    fileBtn.disabled = true;
    try {
      const fd = new FormData();
      fd.append('file', f, f.name);
      const r = await api.playerUpload(fd);
      applyStatus(r);
      toast?.(`Загружен: ${f.name}`);
    } catch (e) { toast?.(e?.message || String(e), true); }
    fileBtn.disabled = false;
    fileIn.value = '';
    renderMap();
  });

  playBtn.addEventListener('click', async () => {
    try { applyStatus(st.playing ? await api.playerPause() : await api.playerPlay()); }
    catch (e) { toast?.(e?.message || String(e), true); }
  });
  stopBtn.addEventListener('click', async () => {
    try { applyStatus(await api.playerStop()); } catch (e) { toast?.(e?.message || String(e), true); }
  });
  loopBtn.addEventListener('click', async () => {
    try { applyStatus(await api.playerLoop(!st.loop)); } catch (e) { toast?.(e?.message || String(e), true); }
  });
  seek.addEventListener('pointerdown', () => { dragging = true; });
  const seekApply = async () => {
    const frame = Math.round((Number(seek.value) / 1000) * st.frames);
    try { applyStatus(await api.playerSeek({ frame })); } catch (e) { /* ignore */ }
  };
  seek.addEventListener('input', () => {
    if (!st.rate) return;
    const cur = (Number(seek.value) / 1000) * (st.frames / st.rate);
    timeEl.textContent = `${fmtTime(cur)} / ${fmtTime(st.frames / st.rate)}`;
  });
  seek.addEventListener('change', async () => { dragging = false; await seekApply(); });
  seek.addEventListener('pointerup', async () => { dragging = false; await seekApply(); });

  document.body.appendChild(backdrop);

  // Первичная загрузка состояния.
  (async () => {
    await refresh();
    renderMap();
    poll = setInterval(async () => { await refresh(); }, 250);
  })();

  return { close, refresh };
}
