/* ==========================================================================
   MIX.G — клиент API движка.

   Тонкая обёртка над fetch: UI никогда не строит URL сам.
   Все вызовы возвращают Promise с распарсенным JSON или бросают ошибку.
   ========================================================================== */

const BASE = '';   // тот же origin, что отдал страницу

async function j(url, opts) {
  const r = await fetch(BASE + url, opts);
  const text = await r.text();
  let data = null;
  try { data = text ? JSON.parse(text) : null; } catch { data = { raw: text }; }
  if (!r.ok) {
    const msg = data && data.error ? data.error : `HTTP ${r.status}`;
    throw new Error(msg);
  }
  return data;
}

const post = (url, body) => j(url, {
  method: 'POST',
  headers: { 'Content-Type': 'application/json' },
  body: JSON.stringify(body ?? {})
});

export const api = {
  base: BASE,

  status:  () => j('/api/status'),
  state:   () => j('/api/state'),
  meters:  () => j('/api/meters'),
  /** RTA мастер-выхода: {bins, low_hz, high_hz, db:[…]} (лог-сетка). */
  spectrum: () => j('/api/spectrum?scope=master'),
  /** RTA с произвольным query (например scope=eq&kind=strip&ch=0&slot=0). */
  spectrumAt: (qs) => j('/api/spectrum' + (qs ? '?' + qs : '')),
  /** Явно включить/выключить тап спектра слота. */
  spectrumTap: (kind, ch, slot) => post('/api/spectrum/tap', { kind, ch, slot }),
  devices: () => j('/api/devices'),
  /** Макс. число каналов HW-устройства: {in_ch, out_ch}. */
  deviceCaps: (id) => j(`/api/device/caps?id=${encodeURIComponent(id)}`),
  plugins: () => j('/api/plugins'),
  /** Фоновый скан CLAP-плагинов (прогресс — через scanStatus). */
  scanPlugins: () => post('/api/plugins/scan'),
  scanStatus:  () => j('/api/plugins/scan/status'),

  // in_ch/out_ch — число каналов входа/выхода (4×4 для виртуального стенда).
  startEngine: (cfg) => post('/api/engine/start', cfg),
  stopEngine:  () => post('/api/engine/stop'),

  /** Глобальный темп (tap-tempo) для синхронизации эффектов. */
  setTempo:    (bpm) => post('/api/tempo', { bpm }),

  /** Быстрый параметр: { target:'strip'|'bus'|'master', ch, param, value } */
  param: (target, ch, param, value) =>
    post('/api/param', { target, ch, param, value }),

  stripAdd:    (name, input, stereo) => post('/api/strip/add', { name, input, stereo: !!stereo }),
  stripRemove: (ch)          => post('/api/strip/remove', { ch }),
  /** Добавить физический выход (пустой). */
  outAdd:      (phys)        => post('/api/out/add', { phys }),

  busAdd: (name) => post('/api/bus/add', { name }),

  /** route: {strip, group} | {strip, send, level_db, pre} | {bus, bus_out} */
  route: (body) => post('/api/route', body),

  slotAdd:       (ch, type, kind = 'strip', slot = -1) => post('/api/slot/add', { ch, type, kind, slot }),
  slotRemove:    (ch, slot, kind = 'strip') => post('/api/slot/remove', { ch, slot, kind }),
  slotBypass:    (ch, slot, bypass, kind = 'strip') => post('/api/slot/bypass', { ch, slot, bypass, kind }),
  slotParam:     (ch, slot, param, value, kind = 'strip') =>
    post('/api/slot/param', { ch, slot, param, value, kind }),
  /** Перестановка слота: порядок обработки меняется (пересборка плана). */
  slotMove:      (ch, from, to, kind = 'strip') =>
    post('/api/slot/move', { ch, kind, from, to }),
  slotParams:    (kind, ch, slot) =>
    j(`/api/slot/params?kind=${encodeURIComponent(kind)}&ch=${ch}&slot=${slot}`),
  /** Метры ядра слота: [GR, env, open, …] в порядке MeterDesc. */
  slotMeters:    (kind, ch, slot) =>
    j(`/api/slot/meters?kind=${encodeURIComponent(kind)}&ch=${ch}&slot=${slot}`),
  /** Описания динамических графиков ядра (АЧХ/transfer/envelope). */
  slotPlots:     (kind, ch, slot) =>
    j(`/api/slot/plots?kind=${encodeURIComponent(kind)}&ch=${ch}&slot=${slot}`),
  /** Данные графика index (points значений). */
  slotPlot:      (kind, ch, slot, index, points = 256) =>
    j(`/api/slot/plot?kind=${encodeURIComponent(kind)}&ch=${ch}&slot=${slot}&index=${index}&points=${points}`),
  /** Сырой снимок ядра (волна/огибающая). */
  slotCapture:   (kind, ch, slot, max = 1024) =>
    j(`/api/slot/capture?kind=${encodeURIComponent(kind)}&ch=${ch}&slot=${slot}&max=${max}`),
  slotAddPlugin: (ch, path, id, kind = 'strip', slot = -1) =>
    post('/api/slot/add_plugin', { ch, kind, slot, plugin: { path, id } }),
  /** Сайдчейн слота: {ch,kind,slot,enabled,source,key_mode,key_freq,key_q,gain_db}. */
  slotSidechain: (body) => post('/api/slot/sidechain', body),

  /* --- AUX / FX --- */
  auxAdd:  (name) => post('/api/aux/add', { name }),
  fxAdd:   (name) => post('/api/fx/add', { name }),
  /** {out, master?, bus?, aux?} — назначение источников на физический выход */
  outputPatch: (body) => post('/api/output/patch', body),
  /** Бинарный кросс-поинт матрицы: {out, source, enabled} */
  outputSet: (out, source, enabled) => post('/api/output/set', { out, source, enabled }),
  outputDelay: (out, delayMs) => post('/api/output/delay', { out, delay_ms: delayMs }),
  /** Снимок для вкладки ROUTING */
  routing: () => j('/api/routing'),

  /* --- Сессии --- */
  sessionList: () => j('/api/session/list'),
  /** layout — документ раскладки UI (exportLayout), сохраняется вместе со звуком. */
  sessionSave: (name, layout) => post('/api/session/save', { name, layout }),
  sessionLoad: (name) => post('/api/session/load', { name }),
  sessionLayout: (name) => j(`/api/session/layout?name=${encodeURIComponent(name)}`),
  sessionRemove: (name) => j(`/api/session/remove?name=${encodeURIComponent(name)}`,
                             { method: 'DELETE' }),

  /* --- Шоу и сцены (шоу = проект, сцена = снимок микса) --- */
  showList: () => j('/api/show/list'),
  showCreate: (name) => post('/api/show/create', { name }),
  showSelect: (name) => post('/api/show/select', { name }),
  showRename: (from, to) => post('/api/show/rename', { from, to }),
  showRemove: (name) => j(`/api/show/remove?name=${encodeURIComponent(name)}`, { method: 'DELETE' }),
  showSceneList: (show) => j('/api/show/scene/list' + (show ? `?show=${encodeURIComponent(show)}` : '')),
  /** layout — документ раскладки UI (exportLayout), сохраняется вместе со звуком. */
  showSceneSave: (name, layout, show) => post('/api/show/scene/save', { name, layout, ...(show ? { show } : {}) }),
  showSceneRecall: (name, show) => post('/api/show/scene/recall', { name, ...(show ? { show } : {}) }),
  showSceneRename: (from, to, show) => post('/api/show/scene/rename', { from, to, ...(show ? { show } : {}) }),
  showSceneRemove: (name, show) => j(
    `/api/show/scene/remove?name=${encodeURIComponent(name)}` + (show ? `&show=${encodeURIComponent(show)}` : ''),
    { method: 'DELETE' }),

  /* --- Многоканальный плеер (входы каналов: physInput = 1000 + k) --- */
  playerStatus: () => j('/api/player/status'),
  playerLoadPath: (path) => post('/api/player/load', { path }),
  /** Загрузка файла: FormData с полем file (multipart). */
  playerUpload: async (formData) => {
    const r = await fetch(BASE + '/api/player/load', { method: 'POST', body: formData });
    const text = await r.text();
    let data = null;
    try { data = text ? JSON.parse(text) : null; } catch { data = { raw: text }; }
    if (!r.ok) {
      const msg = data && data.error ? data.error
        : r.status === 413 ? 'File is too large to upload'
        : `HTTP ${r.status}`;
      throw new Error(msg);
    }
    return data;
  },
  /** Загрузить файл в каталог плеера БЕЗ загрузки в плеер (импорт в плейлист).
   *  FormData с полем file → {ok, path, name}. */
  playerUploadFile: async (formData) => {
    const r = await fetch(BASE + '/api/player/upload', { method: 'POST', body: formData });
    const text = await r.text();
    let data = null;
    try { data = text ? JSON.parse(text) : null; } catch { data = { raw: text }; }
    if (!r.ok) {
      const msg = data && data.error ? data.error
        : r.status === 413 ? 'File is too large to upload'
        : `HTTP ${r.status}`;
      throw new Error(msg);
    }
    return data;
  },
  playerUnload: () => post('/api/player/unload', {}),
  playerPlay: () => post('/api/player/play', {}),
  playerPause: () => post('/api/player/pause', {}),
  playerStop: () => post('/api/player/stop', {}),
  playerSeek: (body) => post('/api/player/seek', body),
  playerLoop: (on) => post('/api/player/loop', { on: !!on }),
  /** Пики формы волны текущего файла: {bins, channels, frames, rate, peaks:[[…]]}. */
  playerWaveform: (path) => j('/api/player/waveform' + (path ? `?path=${encodeURIComponent(path)}` : '')),
  /** Микшер канала файла: {ch, gain|gain_db, mute?, solo?} → {ok, mix}. */
  playerChannel: (body) => post('/api/player/channel', body),
  /** Сбросить микшер каналов файла. */
  playerMixReset: () => post('/api/player/mix_reset', {}),
  /** Патчинг каналов текущего трека: {ok, path, channels, hasSaved, saved, current}. */
  playerPatch: () => j('/api/player/patch'),
  /** Сохранить патчинг текущего трека (в файл пиков). */
  playerPatchSave: () => post('/api/player/patch/save', {}),
  /** Применить сохранённый патчинг текущего трека к микшеру. */
  playerPatchApply: (patch) => post('/api/player/patch/apply', patch ? { patch } : {}),
  /** Выбрать трек из плейлиста: {name, index} — грузит файл в плеер. */
  playerLoadFromPlaylist: (name, index) => post('/api/player/load_from_playlist', { name, index }),
  /** Следующий / предыдущий валидный трек плейлиста (по кругу). */
  playerNext: () => post('/api/player/next', {}),
  playerPrev: () => post('/api/player/prev', {}),
  /** Клик по треку плейлиста (единая логика выбора/игры/паузы). */
  playerJump: (index) => post('/api/player/jump', { index }),
  /** Аудиофайлы в каталоге плеера (для добавления в плейлист). */
  playerLibrary: () => j('/api/player/library'),
  /** Флаг autoPlay трека (автопереход на него продолжает играть). */
  playlistSetAutoPlay: (name, index, on) => post('/api/playlist/auto_play', { name, index, autoPlay: !!on }),

  /* --- Рекордер (многоканальный WAV): /api/recorder/* --- */
  recorderStatus: () => j('/api/recorder/status'),
  recorderSources: () => j('/api/recorder/sources'),
  recorderSetSources: (codes) => post('/api/recorder/sources', { sources: codes }),
  recorderStart: (codes) => post('/api/recorder/start', codes ? { sources: codes } : {}),
  recorderStop: () => post('/api/recorder/stop', {}),

  /* --- Плейлисты (файлы ~/.config/mixg/playlists/<имя>.json) --- */
  playlistList: () => j('/api/playlist/list'),
  playlistCreate: (name) => post('/api/playlist/create', { name }),
  playlistSelect: (name) => post('/api/playlist/select', { name }),
  playlistRename: (from, to) => post('/api/playlist/rename', { from, to }),
  playlistRemove: (name) => j(`/api/playlist/remove?name=${encodeURIComponent(name)}`, { method: 'DELETE' }),
  playlistGet: (name) => j('/api/playlist/get' + (name ? `?name=${encodeURIComponent(name)}` : '')),
  playlistAdd: (name, path, title) => post('/api/playlist/add', { name, path, ...(title ? { title } : {}) }),
  playlistRemoveTrack: (name, index) => post('/api/playlist/remove_track', { name, index }),
  playlistMoveTrack: (name, from, to) => post('/api/playlist/move_track', { name, from, to }),

  /** Метаданные сущности: {kind, ch, name?, input?, group?, main?, phase?, post_master?} */
  entityUpdate: (body) => post('/api/entity/update', body),
  /** Удаление ПОСЛЕДНЕЙ сущности вида (индексы остальных не сдвигаются). */
  entityRemove: (kind) => post('/api/entity/remove', { kind }),

  clearClips: () => post('/api/clip/clear'),

  /* --- Пресеты плагинов (снимок слота: values + sidechain + clap state) --- */
  presetsList: (type) => j(`/api/presets/list?type=${encodeURIComponent(type || '')}`),
  presetSave: (body) => post('/api/presets/save', body),
  presetLoad: (body) => post('/api/presets/load', body),
  presetRemove: (type, name) => j(
    `/api/presets/remove?type=${encodeURIComponent(type)}&name=${encodeURIComponent(name)}`,
    { method: 'DELETE' })
};

/* ---------- Живой опрос метра ----------
 *  Частота ≤ 20 Гц (50 мс) — потолок: чаще брауз��р не рисует и RT-нагрузка
 *  растёт. Частота задаётся настройкой (getInterval, мс). */
/* Частота живых метрок/пиков (Гц), та же, что у метрок в шапке
   (Настройки → Show, localStorage 'mixg.meterHz', по умолчанию 20 Гц,
   потолок 20 — чаще браузер не рисует и растёт RT-нагрузка). */
export function meterHz() {
  try {
    const v = Number(localStorage.getItem('mixg.meterHz')) || 20;
    return Math.max(5, Math.min(20, v));
  } catch { return 20; }
}
/* Интервал опроса (мс) для UI плагинов — чтобы графики/пики обновлялись
   с той же частотой, что и метры. */
export function meterPollMs() {
  return Math.max(50, Math.round(1000 / meterHz()));
}

export function startMeterPolling(onMeters, getInterval = () => 50) {
  let alive = true;
  let timer = null;

  const tick = async () => {
    if (!alive) return;
    try {
      const m = await api.meters();
      if (alive) onMeters(m);
    } catch { /* движок выключен — просто пропускаем кадр */ }
    if (alive) timer = setTimeout(tick, Math.max(50, Number(getInterval()) || 50));
  };
  tick();

  return () => { alive = false; clearTimeout(timer); };
}
