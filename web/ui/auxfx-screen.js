/* ==========================================================================
   MIX.G — режимы AUX и FX.

   Оба устроены одинаково (по решению пользователя):
     ┌ вкладки созданных AUX / FX-каналов ──────────────┐
     │ фейдеры ПОСЫЛОВ каналов и шин в выбранную шину    │
     └───────────────────────────────────────────────────┘

   Разница только в назначении (монитор vs эффекты) и в том, что у FX-канала
   свои 8 слотов (редактируются в EDIT, а не здесь).
   ========================================================================== */

const el = (tag, cls, html) => {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  if (html != null) e.innerHTML = html;
  return e;
};

/* ---------- Один фейдер посыла ---------- */
function sendStrip(source, level, onChange) {
  const s = el('div', 'send-strip');
  s.style.setProperty('--fc', `var(${source.color})`);

  const name = el('div', 'send-name', source.name);
  name.style.color = `var(${source.color})`;

  const meter = el('div', 'send-meter');
  const bar = el('div', 'send-meter-bar');
  meter.appendChild(bar);

  // Фейдер посыла — компактный, но той же формы (круглая ручка).
  const fader = el('div', 'send-fader');
  const track = el('div', 'send-track');
  const fill = el('div', 'send-fill');
  const cap = el('div', 'send-cap');
  fader.append(track, fill, cap);

  const MIN = -60, MAX = 6;
  let v = level;
  const layout = () => {
    const H = fader.clientHeight || 220, pad = 12, capH = 26;
    const usable = H - 2 * pad;
    const frac = Math.max(0, Math.min(1, (MAX - v) / (MAX - MIN)));
    const y = pad + frac * usable;
    cap.style.top = (y - capH / 2) + 'px';
    fill.style.top = (y + capH / 2) + 'px';
    fill.style.bottom = pad + 'px';
  };
  let drag = null;
  cap.addEventListener('pointerdown', e => {
    e.preventDefault();
    cap.setPointerCapture(e.pointerId);
    drag = { off: e.clientY - fader.getBoundingClientRect().top };
  });
  cap.addEventListener('pointermove', e => {
    if (!drag) return;
    const H = fader.clientHeight || 220, pad = 12, usable = H - 2 * pad;
    const r = fader.getBoundingClientRect();
    const frac = Math.max(0, Math.min(1, (e.clientY - r.top - pad) / usable));
    v = MAX - frac * (MAX - MIN);
    layout();
    onChange && onChange(v);
  });
  cap.addEventListener('pointerup', () => { drag = null; });
  cap.addEventListener('dblclick', () => { v = 0; layout(); onChange && onChange(v); });

  requestAnimationFrame(layout);

  const value = el('div', 'send-value');
  const showValue = () => {
    value.textContent = v <= MIN ? '−∞' : (v > 0 ? '+' : '') + v.toFixed(1);
  };
  const origChange = onChange;
  onChange = (nv) => { showValue(); origChange && origChange(nv); };
  showValue();

  s.append(name, meter, fader, value);
  s._setLevel = lv => { bar.style.height = (Math.max(0, Math.min(1, lv)) * 100) + '%'; };
  return s;
}

/* ---------- Окно AUX / FX ---------- */
export function renderAuxFxScreen({
  screen, kind, busItems, sourceItems, activeBus, onSelectBus
}) {
  const root = el('div', 'auxfx-screen');

  // ---- вкладки шин ----
  const tabs = el('div', 'auxfx-tabs');
  busItems.forEach((bus, i) => {
    const t = el('button', 'auxfx-tab' + (i === activeBus ? ' active' : ''), bus.name);
    t.style.setProperty('--fc', `var(${bus.color})`);
    t.addEventListener('click', () => onSelectBus(i));
    tabs.appendChild(t);
  });
  const add = el('button', 'auxfx-add', '+ ' + (kind === 'aux' ? 'AUX' : 'FX'));
  add.addEventListener('click', () => { /* создание шины — следующий шаг */ });
  tabs.appendChild(add);
  root.appendChild(tabs);

  // ---- заголовок выбранной шины ----
  const bus = busItems[activeBus] || { name: '—' };
  const head = el('div', 'auxfx-head');
  const title = el('div', 'auxfx-title', kind === 'aux' ? 'Мониторные посылы' : 'Посылы в эффекты');
  const target = el('div', 'auxfx-target', `→ ${bus.name}`);
  target.style.color = `var(${bus.color || '--a1'})`;
  head.append(title, target);
  root.appendChild(head);

  // ---- сетка фейдеров посылов ----
  const grid = el('div', 'send-grid');
  sourceItems.forEach(src => {
    const level = src.sendLevels?.[activeBus] ?? -12;
    const stripEl = sendStrip(src, level, v => {
      if (!src.sendLevels) src.sendLevels = [];
      src.sendLevels[activeBus] = v;
    });
    grid.appendChild(stripEl);
    stripEl._src = src;
  });
  root.appendChild(grid);

  // живой уровень
  let t0 = performance.now();
  (function tick(now) {
    if (!grid.isConnected) return;
    grid.querySelectorAll('.send-strip').forEach((s, i) => {
      const v = 0.2 + 0.45 * Math.abs(Math.sin(now / 600 + i * 0.9));
      s._setLevel && s._setLevel(v);
    });
    requestAnimationFrame(tick);
  })(t0);

  return root;
}
