/* ==========================================================================
   MIX.G — стартовый экран (headless-микшер).

   Поток при открытии страницы:
     1) Логотип MIX.G.
     2) Сканирование CLAP-плагинов (сервер — в фоне) → прогресс-бар.
     3) Окно выбора HW-устройства ALSA (только hw:X,Y): выход/вход,
        частота, буфер → кнопка «Старт».
     4) По «Старт» открывается общий вид микшера (onReady).

   Если движок уже запущен (например, перезагрузка страницы во время работы) —
   сразу onReady(), без скана и выбора: сцену не роняем.
   ========================================================================== */

const PERIODS = [32, 48, 64, 96, 128, 192, 256, 512, 1024];
const RATES = [44100, 48000, 88200, 96000, 192000];

const el = (tag, cls, html) => {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  if (html != null) e.innerHTML = html;
  return e;
};

const sleep = (ms) => new Promise(r => setTimeout(r, ms));

/**
 * @param {object} o
 *   api            — клиент API (scanPlugins/scanStatus/devices/startEngine/status)
 *   onReady()      — вызвать, когда можно показывать микшер
 */
export async function runBootScreen({ api, onReady }) {
  // Оверлей создаём СРАЗУ (синхронно), чтобы стартовый экран гарантированно
  // появился, пока идут сетевые проверки. Если движок уже играет — уберём.
  const root = el('div', 'boot');
  const stage = el('div', 'boot-stage');
  root.append(stage);
  document.body.append(root);

  // Логотип виден сразу, до любых запросов.
  const preLogo = el('div', 'boot-logo');
  preLogo.innerHTML = '<img class="boot-logo-img" src="pointG.svg" alt=""><span class="boot-logo-mix">MIX</span><span class="boot-logo-dot">.</span><span class="boot-logo-g">G</span>';
  stage.append(preLogo, el('div', 'boot-sub', 'headless live mixer'));

  // Если движок уже ИГРАЕТ на устройстве — сразу в микшер.
  // running=true бывает и без реального звука: start() выставляет running
  // даже если openPcm() не удался (device_lost=true, device_out — стале).
  // Поэтому пропускаем boot ТОЛЬКО если running && !device_lost && есть карта.
  try {
    const st = await api.status();
    const dev = (st && st.device_out) || '';
    const lost = !!(st && st.device_lost);
    const playing = st && st.running && !lost && dev && !dev.includes('(out)');
    if (playing) { root.remove(); onReady && onReady(); return; }
  } catch { /* движок недоступен — показываем стартовую страницу */ }

  stage.innerHTML = '';

  // ---------- Шаг 1: логотип + скан ----------
  const logo = el('div', 'boot-logo');
  logo.innerHTML = '<img class="boot-logo-img" src="pointG.svg" alt=""><span class="boot-logo-mix">MIX</span><span class="boot-logo-dot">.</span><span class="boot-logo-g">G</span>';
  const sub = el('div', 'boot-sub', 'headless live mixer');
  const scanLine = el('div', 'boot-scanlabel', 'Scanning plugins…');
  const barWrap = el('div', 'boot-barwrap');
  const bar = el('div', 'boot-bar');
  barWrap.append(bar);
  const scanCount = el('div', 'boot-scancount', '');
  stage.append(logo, sub, scanLine, barWrap, scanCount);

  // Запуск фонового скана + опрос прогресса.
  let plugins = [];
  try {
    await api.scanPlugins();
    for (;;) {
      const s = await api.scanStatus();
      const total = Math.max(1, s.total || 0);
      const done = Math.min(total, s.done || 0);
      const pct = s.phase === 'done' ? 100 : Math.round(100 * done / total);
      bar.style.width = pct + '%';
      scanCount.textContent = `${done} / ${s.total || 0} files · found ${s.count || 0}`;
      if (s.phase === 'done') { plugins = s.plugins || []; break; }
      if (s.phase === 'error') { scanLine.textContent = 'Scan: ' + (s.error || 'error'); break; }
      await sleep(120);
    }
    scanLine.textContent = `Plugins: found ${plugins.length}`;
  } catch (e) {
    // Скан не критичен для запуска звука — идём дальше.
    scanLine.textContent = 'Scan unavailable — continuing';
  }
  await sleep(200);

  // ---------- Шаг 2: выбор устройства ----------
  stage.innerHTML = '';
  const title = el('div', 'boot-logo boot-logo-sm');
  title.innerHTML = '<img class="boot-logo-img" src="pointG.svg" alt=""><span class="boot-logo-mix">MIX</span><span class="boot-logo-dot">.</span><span class="boot-logo-g">G</span>';
  stage.append(title);

  const panel = el('div', 'boot-panel');
  const head = el('div', 'boot-panel-title', 'Audio start — HW device (ALSA)');
  panel.append(head);

  // Список HW-устройств.
  let hw = [];
  try { ({ hw } = await api.devices()); } catch { hw = []; }
  hw = Array.isArray(hw) ? hw : [];

  const mkSelect = (label, { allowEmpty, dir } = {}) => {
    const wrap = el('label', 'boot-field');
    wrap.append(el('span', 'boot-lbl', label));
    const sel = el('select', 'boot-select');
    if (allowEmpty) { const o = el('option', null, '— no input (playback only) —'); o.value = ''; sel.append(o); }
    // dir='out'/'in' — фильтр по направлению (io='both' подходит всегда).
    const list = dir ? hw.filter(d => d.io === 'both' || d.io === dir) : hw;
    for (const d of list) {
      const val = d.hw_num || d.id;
      const shortId = d.hw_num || d.id;
      const o = el('option', null, `${shortId} — ${d.name}${d.card ? ' [' + d.card + ']' : ''}`);
      o.value = val;
      sel.append(o);
    }
    wrap.append(sel);
    return { wrap, sel };
  };

  const outSel = mkSelect('Output', { dir: 'out' });
  const inSel  = mkSelect('Input', { allowEmpty: true, dir: 'in' });

  const rateWrap = el('label', 'boot-field');
  rateWrap.append(el('span', 'boot-lbl', 'Rate, Hz'));
  const rate = el('select', 'boot-select');
  RATES.forEach(r => { const o = el('option', null, String(r)); o.value = String(r); if (r === 48000) o.selected = true; rate.append(o); });
  rateWrap.append(rate);

  const perWrap = el('label', 'boot-field');
  perWrap.append(el('span', 'boot-lbl', 'Buffer, samples'));
  const period = el('select', 'boot-select');
  PERIODS.forEach(p => { const o = el('option', null, String(p)); o.value = String(p); if (p === 64) o.selected = true; period.append(o); });
  perWrap.append(period);

  const row1 = el('div', 'boot-row'); row1.append(outSel.wrap, inSel.wrap);
  const row2 = el('div', 'boot-row'); row2.append(rateWrap, perWrap);

  // Определение максимального числа каналов выбранного устройства.
  const capsLine = el('div', 'boot-hint', 'Channels: detecting…');
  let caps = { in: -1, out: -1 };   // макс. каналы текущего устройства

  const probeCaps = async () => {
    const id = outSel.sel.value;
    caps = { in: -1, out: -1 };
    capsLine.textContent = 'Channels: detecting…';
    if (!id) { capsLine.textContent = 'Channels: —'; return; }
    try {
      const c = await api.deviceCaps(id);
      caps.out = c.out_ch > 0 ? c.out_ch : -1;
      caps.in  = c.in_ch  > 0 ? c.in_ch  : -1;
      const io = [];
      if (caps.in > 0)  io.push(`in ${caps.in}`);
      if (caps.out > 0) io.push(`out ${caps.out}`);
      capsLine.textContent = 'Device channels: ' + (io.length ? io.join(' · ') : 'unknown');
    } catch {
      capsLine.textContent = 'Channels: detection failed (device busy?)';
    }
  };

  const err = el('div', 'boot-err');

  const actions = el('div', 'boot-actions');
  const startBtn = el('button', 'boot-start', 'START');
  actions.append(startBtn);

  const hint = el('div', 'boot-hint',
    'Hardware only (hw:X,Y) — direct card access, minimum latency. ' +
    'Input may be left empty (playback only).');

  if (!hw.length) {
    err.textContent = 'No HW devices found. Check the card is connected and ALSA sees it (aplay -l).';
  }

  panel.append(row1, row2, capsLine, hint, err, actions);
  stage.append(panel);

  outSel.sel.addEventListener('change', probeCaps);
  probeCaps();

  let busy = false;
  const doStart = async () => {
    if (busy) return;
    if (!outSel.sel.value) { err.textContent = 'Select an output device'; return; }
    busy = true;
    startBtn.textContent = 'Opening device…';
    startBtn.disabled = true;
    err.textContent = '';
    // Число каналов = максимальное у выбранного устройства (определяется
    // через /api/device/caps). Если не удалось — пусть решает движок.
    const cfg = {
      transport: 'alsa',
      out_device: outSel.sel.value,
      in_device: inSel.sel.value || '',
      rate: Number(rate.value) || 48000,
      period: Number(period.value) || 64,
    };
    if (caps.out > 0) cfg.out_ch = caps.out;
    if (caps.in  > 0) cfg.in_ch  = caps.in;
    try {
      await api.startEngine(cfg);
      root.classList.add('boot-hide');
      setTimeout(() => root.remove(), 260);
      onReady && onReady();
    } catch (e) {
      err.textContent = (e && e.message) || String(e);
      startBtn.textContent = 'START';
      startBtn.disabled = false;
      busy = false;
    }
  };
  startBtn.addEventListener('click', doStart);
  outSel.sel.focus();
}
