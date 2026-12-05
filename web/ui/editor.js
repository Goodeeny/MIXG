/* ==========================================================================
   MIX.G — редактор раскладки.

   Работает с моделью из layout-model.js и отрендеренным DOM:
     • клик по блоку — выделение;
     • перетаскивание блока — по сетке со снапом;
     • уголок справа-снизу — ресайз по сетке;
     • панель свойств (снизу) — точные x/y/w/h, цвет, подпись, привязка;
     • добавление/удаление блоков.

   Редактор ничего не знает про звук: он меняет только модель и вызывает
   onModelChange, чтобы хост мог перерисовать.

   ДВА РЕЖИМА ВЫДЕЛЕНИЯ
     strip    — правка шаблона полосы (влияет на ВСЕ полосы сразу)
     fixed    — правка фиксированного блока экрана (заголовки, вкладки)
   ========================================================================== */

import {
  BLOCK_KINDS, KIND_DEFAULTS, ACCENTS, BINDABLE, blockStyle,
  clampBlock, makeBlock, gridX, gridY, blockProblems
} from './layout-model.js';

export class LayoutEditor {
  /**
   * @param {object} opts
   *   screen        — объект экрана (мутируется)
   *   root          — DOM-контейнер экрана
   *   onChange      — () => void, перерисовать после изменения
   *   onSelect      — (block|null, scope) => void
   */
  constructor({ screen, root, onChange, onSelect, onGestureStart, onGestureEnd }) {
    this.screen = screen;
    this.root = root;
    this.onChange = onChange || (() => {});
    this.onSelect = onSelect || (() => {});
    this.onGestureStart = onGestureStart || (() => {});
    this.onGestureEnd = onGestureEnd || (() => {});
    this.selected = null;
    this.scope = null;            // 'template' | 'fixed'
    this.activeZone = 'channels'; // какой шаблон зоны редактируется
    this.dragging = null;
    this.enabled = false;
  }

  /** Текущий редактируемый шаблон. */
  template() {
    const t = this.screen.templates || {};
    return t[this.activeZone] || t.channels;
  }

  setActiveZone(kind) {
    this.activeZone = kind;
    this.clearSelection();
  }

  setEnabled(on) {
    this.enabled = !!on;
    this.root.classList.toggle('editing', this.enabled);
    if (!this.enabled) this.clearSelection();
  }

  /* ------------------------- Выделение ------------------------- */

  clearSelection() {
    this.root.querySelectorAll('.block.sel').forEach(e => e.classList.remove('sel'));
    this.selected = null;
    this.scope = null;
    this.onSelect(null, null);
  }

  select(block, scope, domEl) {
    this.root.querySelectorAll('.block.sel').forEach(e => e.classList.remove('sel'));
    this.selected = block;
    this.scope = scope;
    if (domEl) domEl.classList.add('sel');
    this.onSelect(block, scope);
  }

  /* ------------------------- Поиск блока по DOM ------------------------- */

  findBlockFor(el) {
    const id = el.dataset.blockId;
    if (!id) return null;
    if (el.dataset.scope === 'fixed')
      return { block: this.screen.fixedBlocks.find(b => b.id === id), scope: 'fixed' };
    // Шаблонные блоки: ищем в шаблоне той зоны, к которой принадлежит полоса.
    const zoneKind = el.dataset.zone || this.activeZone;
    const tpl = this.screen.templates?.[zoneKind];
    if (!tpl) return null;
    return { block: tpl.blocks.find(b => b.id === id), scope: 'template', zone: zoneKind };
  }

  /* ------------------------- Перетаскивание ------------------------- */

  beginDrag(el, block, scope, e, mode) {
    if (!this.enabled) return;
    e.preventDefault();
    e.stopPropagation();

    const cw = gridX(this.screen);
    const chh = gridY(this.screen);
    const start = {
      mx: e.clientX, my: e.clientY,
      x: block.x, y: block.y, w: block.w, h: block.h
    };
    this.dragging = { block, scope, mode };

    // Панель свойств во время жеста скрыта: она перекрывает полосу и мешает
    // тянуть, а координаты и так показывает подсказка у курсора.
    this.onGestureStart?.();

    // Жест слушаем на window и снимаем строго по pointerId. Старый код вешал
    // обработчики на window, но перерисовывал экран прямо в pointerup —
    // элемент исчезал, браузер выбрасывал ошибку в консоль и панель
    // оставалась в промежуточном состоянии.
    const pointerId = e.pointerId;
    let moved = false;

    const move = (ev) => {
      if (ev.pointerId !== pointerId) return;
      const dx = Math.round((ev.clientX - start.mx) / cw);
      const dy = Math.round((ev.clientY - start.my) / chh);
      if (dx === 0 && dy === 0 && !moved) return;   // ничего не изменилось
      moved = true;
      if (mode === 'move') {
        block.x = Math.max(0, start.x + dx);
        block.y = Math.max(0, start.y + dy);
      } else {
        block.w = Math.max(1, start.w + dx);
        block.h = Math.max(1, start.h + dy);
      }
      clampBlock(this.screen, block);
      // Позицию обновляем точечно, без перерисовки экрана: перерисовка
      // убила бы элемент под курсором, и жест оборвался бы.
      Object.assign(el.style, blockStyle(this.screen, block));
      this.showHint(`x ${block.x}  y ${block.y}   ${block.w}×${block.h}`);
    };

    const finish = (ev) => {
      if (ev && ev.pointerId !== undefined && ev.pointerId !== pointerId) return;
      window.removeEventListener('pointermove', move);
      window.removeEventListener('pointerup', finish);
      window.removeEventListener('pointercancel', finish);
      this.hideHint();
      this.dragging = null;
      this.onGestureEnd?.();

      // Перерисовка — ПОСЛЕ снятия обработчиков, и только если что-то менялось:
      // иначе клик по блоку вызывал полную переработку DOM без причины.
      if (moved) {
        // блок мог выйти за рамку полосы — расширяем её
        this.fitTemplate();
        this.onChange();
      }
      this.onSelect(block, scope);
    };

    window.addEventListener('pointermove', move);
    window.addEventListener('pointerup', finish);
    window.addEventListener('pointercancel', finish);
  }

  showHint(text) {
    let h = document.getElementById('__edit-hint');
    if (!h) {
      h = document.createElement('div');
      h.id = '__edit-hint';
      document.body.appendChild(h);
    }
    h.textContent = text;
    h.style.cssText = `
      position:fixed;right:16px;bottom:16px;padding:6px 10px;border-radius:6px;
      background:rgba(20,22,26,.95);color:#d8dbe2;border:1px solid #414755;
      font:12px ui-monospace,monospace;z-index:9999;pointer-events:none`;
  }
  hideHint() {
    const h = document.getElementById('__edit-hint');
    if (h) h.remove();
  }

  /* ------------------------- Размер шаблона ------------------------- */

  /**
   * Подогнать размер шаблона под его блоки.
   *
   * Без этого полоса «не росла» вслед за блоками: тянешь фейдер вниз или
   * двигаешь кнопку — она оказывается ВНЕ полосы и налезает на соседнюю
   * зону. Шаблон — это рамка полосы, он обязан вмещать всё содержимое.
   */
  fitTemplate() {
    const tpl = this.template();
    if (!tpl) return;
    let w = 0, h = 0;
    for (const b of tpl.blocks) {
      w = Math.max(w, b.x + b.w);
      h = Math.max(h, b.y + b.h);
    }
    // Пустой шаблон не должен схлопнуться в ноль.
    tpl.w = Math.max(1, w);
    tpl.h = Math.max(1, h);
  }

  /* ------------------------- Добавление / удаление ------------------------- */

  addBlock(kind, x, y) {
    const tpl = this.template();
    const b = makeBlock(kind, { x: x ?? 0, y: y ?? 0 });
    tpl.blocks.push(b);
    this.fitTemplate();
    this.onChange();
    return b;
  }

  removeSelected() {
    if (!this.selected) return;
    if (this.scope === 'template') {
      const a = this.template().blocks;
      const i = a.indexOf(this.selected);
      if (i >= 0) a.splice(i, 1);
    } else {
      const a = this.screen.fixedBlocks;
      const i = a.indexOf(this.selected);
      if (i >= 0) a.splice(i, 1);
    }
    this.clearSelection();
    this.fitTemplate();
    this.onChange();
  }

  duplicateSelected() {
    const b = this.selected;
    if (!b) return;
    const copy = makeBlock(b.kind, {
      x: b.x + 1, y: b.y, w: b.w, h: b.h,
      color: b.color, bind: b.bind ? { ...b.bind } : null,
      props: { ...b.props }
    });
    (this.scope === 'template' ? this.template().blocks : this.screen.fixedBlocks).push(copy);
    this.onChange();
  }
}

/* ==========================================================================
   Панель свойств (выезжающая снизу)
   ========================================================================== */

export function buildPropertyPanel({ onAdd, onDelete, onDuplicate, onChanged, onZoneChange }) {
  const panel = document.createElement('div');
  panel.className = 'props-panel';
  panel.innerHTML = `
    <div class="pp-head" data-drag>
      <span class="pp-grip">⠿</span>
      <span class="pp-title">Свойства</span>
      <span class="pp-sub" data-sub>блок не выбран</span>
      <span class="pp-grow"></span>
      <button class="pp-btn" data-act="dup" title="Дублировать">⧉</button>
      <button class="pp-btn danger" data-act="del" title="Удалить">✕</button>
      <button class="pp-btn" data-act="close" title="Закрыть">×</button>
    </div>
    <div class="pp-body" data-body></div>
    <div class="pp-add">
      <span class="pp-add-label">Шаблон:</span>
      <span data-zones-wrap class="pp-zones"></span>
    </div>
    <div class="pp-add">
      <span class="pp-add-label">Добавить:</span>
      <span data-add-wrap></span>
    </div>`;
  const body = panel.querySelector('[data-body]');
  const sub = panel.querySelector('[data-sub]');

  /* ---------- Плавающее окно: перетаскивание и закрытие ----------
     Панель не занимает полосу экрана и не мешает работе с полосами:
     открывается правой кнопкой по блоку, перетаскивается за шапку,
     закрывается крестиком, Esc или повторным правым кликом мимо. */
  panel.querySelector('[data-act="close"]').addEventListener('click', () => hide());

  const headEl = panel.querySelector('[data-drag]');
  let dragOff = null;
  const onHeadMove = (e) => {
    if (!dragOff) return;
    // Держим окно в пределах экрана, чтобы его нельзя было потерять.
    const w = panel.offsetWidth, h = panel.offsetHeight;
    const x = Math.min(Math.max(0, e.clientX - dragOff.x), window.innerWidth - w);
    const y = Math.min(Math.max(0, e.clientY - dragOff.y), window.innerHeight - h);
    panel.style.left = x + 'px';
    panel.style.top = y + 'px';
    panel.style.right = 'auto';
    panel.style.bottom = 'auto';
  };
  const onHeadUp = () => {
    if (!dragOff) return; dragOff = null;
    window.removeEventListener('pointermove', onHeadMove);
    window.removeEventListener('pointerup', onHeadUp);
    window.removeEventListener('pointercancel', onHeadUp);
  };
  headEl.addEventListener('pointerdown', e => {
    if (e.target.closest('button')) return;   // кнопки в шапке — не тащим
    e.preventDefault();
    const r = panel.getBoundingClientRect();
    dragOff = { x: e.clientX - r.left, y: e.clientY - r.top };
    window.addEventListener('pointermove', onHeadMove);
    window.addEventListener('pointerup', onHeadUp);
    window.addEventListener('pointercancel', onHeadUp);
  });

  /* ---------- Открытие / закрытие ---------- */
  function openAt(clientX, clientY) {
    panel.classList.add('open');
    // Позиция у курсора, но с поправкой на границы экрана.
    const w = panel.offsetWidth || 320, h = panel.offsetHeight || 260;
    const x = Math.min(Math.max(0, clientX + 12), window.innerWidth - w - 8);
    const y = Math.min(Math.max(0, clientY + 12), window.innerHeight - h - 8);
    panel.style.left = x + 'px';
    panel.style.top = y + 'px';
    panel.style.right = 'auto';
    panel.style.bottom = 'auto';
  }
  function hide() {
    panel.classList.remove('open');
  }
  const isOpen = () => panel.classList.contains('open');

  // Переключатель редактируемого шаблона (зоны)
  const zonesWrap = panel.querySelector('[data-zones-wrap]');
  const ZONE_NAMES = { channels:'Каналы', subgroup:'Сабгруппы', aux:'AUX', fx:'FX', master:'Мастер' };
  Object.entries(ZONE_NAMES).forEach(([kind, label]) => {
    const b = document.createElement('button');
    b.className = 'pp-add-btn pp-zone';
    b.textContent = label;
    b.dataset.zone = kind;
    b.addEventListener('click', () => {
      zonesWrap.querySelectorAll('.pp-zone').forEach(x => x.classList.remove('on'));
      b.classList.add('on');
      onZoneChange(kind);
    });
    zonesWrap.appendChild(b);
  });
  zonesWrap.querySelector('.pp-zone').classList.add('on');

  // Кнопки добавления по видам
  const addWrap = panel.querySelector('[data-add-wrap]');
  Object.entries(BLOCK_KINDS).forEach(([kind, info]) => {
    const b = document.createElement('button');
    b.className = 'pp-add-btn';
    b.textContent = `${info.icon} ${info.label}`;
    b.title = `Добавить «${info.label}»`;
    b.addEventListener('click', () => onAdd(kind));
    addWrap.appendChild(b);
  });

  panel.querySelector('[data-act="del"]').addEventListener('click', onDelete);
  panel.querySelector('[data-act="dup"]').addEventListener('click', onDuplicate);

  function field(label, input) {
    const row = document.createElement('label');
    row.className = 'pp-field';
    const l = document.createElement('span');
    l.textContent = label;
    row.append(l, input);
    return row;
  }

  function num(v, onChange, min, max) {
    const i = document.createElement('input');
    i.type = 'number';
    i.value = v;
    if (min != null) i.min = min;
    if (max != null) i.max = max;
    i.addEventListener('input', () => {
      const n = parseInt(i.value, 10);
      if (!Number.isNaN(n)) onChange(n);
    });
    return i;
  }

  function show(block, scope) {
    body.innerHTML = '';
    if (!block) {
      sub.textContent = 'блок не выбран';
      panel.classList.remove('has-selection');
      return;
    }
    panel.classList.add('has-selection');
    sub.textContent = `${BLOCK_KINDS[block.kind]?.label || block.kind} · ${scope === 'template' ? 'шаблон зоны' : 'блок экрана'}`;

    body.appendChild(field('X', num(block.x, v => { block.x = v; onChanged(); }, 0)));
    body.appendChild(field('Y', num(block.y, v => { block.y = v; onChanged(); }, 0)));
    body.appendChild(field('Ш', num(block.w, v => { block.w = v; onChanged(); }, 1)));
    body.appendChild(field('В', num(block.h, v => { block.h = v; onChanged(); }, 1)));

    // Цвет
    const colors = document.createElement('div');
    colors.className = 'pp-colors';
    ACCENTS.forEach(c => {
      const sw = document.createElement('button');
      sw.className = 'pp-sw' + (block.color === c ? ' on' : '');
      sw.style.background = `var(${c})`;
      sw.title = c;
      sw.addEventListener('click', () => {
        block.color = c;
        colors.querySelectorAll('.pp-sw').forEach(x => x.classList.remove('on'));
        sw.classList.add('on');
        onChanged();
      });
      colors.appendChild(sw);
    });
    const colorRow = document.createElement('div');
    colorRow.className = 'pp-field';
    const cl = document.createElement('span');
    cl.textContent = 'Цвет';
    colorRow.append(cl, colors);
    body.appendChild(colorRow);

    // Подпись (для button/toggle/label)
    if ('text' in block.props) {
      const inp = document.createElement('input');
      inp.type = 'text';
      inp.value = block.props.text;
      inp.addEventListener('input', () => { block.props.text = inp.value; onChanged(); });
      body.appendChild(field('Текст', inp));
    }

    // Привязка
    const allowed = BINDABLE[block.kind] || [];
    if (allowed.length) {
      const sel = document.createElement('select');
      const none = document.createElement('option');
      none.value = ''; none.textContent = '— не привязан —';
      sel.appendChild(none);
      allowed.forEach(p => {
        const o = document.createElement('option');
        o.value = p; o.textContent = p;
        if (block.bind && block.bind.param === p) o.selected = true;
        sel.appendChild(o);
      });
      sel.addEventListener('change', () => {
        block.bind = sel.value ? { target: 'channel', param: sel.value } : null;
        onChanged();
        show(block, scope);
      });
      body.appendChild(field('Привязка', sel));
    }

    // Предупреждения
    const probs = blockProblems(block);
    if (probs.length) {
      const w = document.createElement('div');
      w.className = 'pp-warn';
      w.textContent = '⚠ ' + probs.join('; ');
      body.appendChild(w);
    }
  }

  return { el: panel, show, hide, openAt, isOpen };
}
