/* ==========================================================================
   MIX.G — вкладка ROUTING (как в livemixer, без ролей шин).

   Три подвкладки:
     IN    — физ. входы (строки) × каналы (колонки): какой вход слушает канал.
             Кнопка «+ Канал».
     BUSES — каналы (строки) × сабгруппы (колонки): assign main в группу.
             Плюс посылы: каналы × AUX / FX (пре/пост, уровень).
             Кнопки «+ Сабгруппа / + AUX / + FX».
     OUT   — источники (строки) × физ. выходы (колонки): кросс-поинты.

   Модуль только рисует; все действия — колбэками (сеть в index.html).
   ========================================================================== */

const el = (tag, cls, html) => {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  if (html != null) e.innerHTML = html;
  return e;
};

// Кнопка-кросс-поинт (общая для всех матриц).
function xpt(on, title, onClick) {
  const b = el('button', 'xpt' + (on ? ' on' : ''), on ? '●' : '·');
  b.title = title;
  b.addEventListener('click', onClick);
  return b;
}

// Заголовок колонки (вертикально) + необязательное удаление.
function colHead(label, sub, onDel) {
  const th = el('th');
  const wrap = el('div', 'collbl-wrap');
  wrap.appendChild(el('div', 'collbl', label));
  if (sub) wrap.appendChild(el('div', 'collbl-sub', sub));
  if (onDel) {
    const d = el('button', 'coldel', '×');
    d.title = 'Удалить';
    d.addEventListener('click', onDel);
    wrap.appendChild(d);
  }
  th.appendChild(wrap);
  return th;
}

function table(headRow, bodyRows) {
  const tbl = el('table', 'patch-tbl');
  const thead = el('thead');
  // headRow — уже готовый <tr>: не заворачиваем повторно (иначе вложенные tr ломают сетку).
  thead.appendChild(headRow);
  tbl.appendChild(thead);
  const body = el('tbody');
  bodyRows.forEach(r => body.appendChild(r));
  tbl.appendChild(body);
  return tbl;
}

/**
 * @param {object} opts
 * @param {object} opts.data   снимок /api/routing
 * @param {object} opts.handlers {
 *   onPatchInput(ch,input), onAssign(ch,group), onRemoveChannel(id),
 *   onAddChannel(), onAddBus(), onAddAux(), onAddFx(),
 *   onRemoveBus(id), onRemoveAux(id), onRemoveFx(id),
 *   onOutputSet(out,source,enabled), onSend(src,kind,destId,level,pre),
 *   onRefresh()
 * }
 * @param {string} opts.tab  'in'|'buses'|'out'
 */
export function renderRouting({ data, handlers = {}, tab = 'in' }) {
  const root = el('div', 'routing-screen');
  const d = data || {};
  const chans = d.channels || [];
  const buses = d.buses || [];
  const auxes = d.auxes || [];
  const fx = d.fx || [];
  const outs = d.outs || [];
  const nIn = d.numInputs || 0;

  // ---- подвкладки ----
  const tabs = el('div', 'patch-tabs');
  const panes = {};   // k → pane-элемент; заполняется при создании панелей ниже
  [['in', 'IN'], ['buses', 'BUSES'], ['out', 'OUT']].forEach(([k, lbl]) => {
    const b = el('button', 'patch-tab' + (k === tab ? ' active' : ''), lbl);
    b.dataset.pt = k;
    b.addEventListener('click', () => {
      tabs.querySelectorAll('.patch-tab').forEach(x => x.classList.toggle('active', x.dataset.pt === k));
      Object.entries(panes).forEach(([pk, p]) => { p.style.display = pk === k ? 'block' : 'none'; });
    });
    tabs.appendChild(b);
  });

  // ---- IN ----
  const inPane = el('div', 'patch-pane');
  panes.in = inPane;
  inPane.style.display = tab === 'in' ? 'block' : 'none';
  {
    const bar = el('div', 'patch-bar');
    const add = el('button', 'patch-add', '+ Канал');
    add.addEventListener('click', () => handlers.onAddChannel?.());
    bar.append(add, el('span', 'patch-hint', `${nIn} вх. × ${chans.length} кан.`));
    inPane.appendChild(bar);
    if (!chans.length) inPane.appendChild(el('div', 'patch-empty', 'Нет каналов — нажмите + Канал.'));
    else {
      const hr = el('tr');
      hr.appendChild(el('th', 'rowlbl', 'IN \\ CH'));
      chans.forEach(c => {
        const sub = c.input < 0 ? '—'
                  : c.stereo ? ('In ' + (c.input + 1) + '+' + (c.input + 2))
                  : ('In ' + (c.input + 1));
        hr.appendChild(colHead(c.name || ('CH ' + (c.id + 1)), sub,
          () => handlers.onRemoveChannel?.(c.id)));
      });
      const rows = [];
      for (let i = 0; i < nIn; ++i) {
        const tr = el('tr');
        tr.appendChild(el('td', 'rowlbl', 'In ' + (i + 1)));
        chans.forEach(c => {
          const td = el('td');
          // стерео-канал занимает два входа: input и input+1
          const onMain = c.input === i;
          const onPair = !!c.stereo && c.input >= 0 && c.input + 1 === i;
          const on = onMain || onPair;
          td.appendChild(xpt(on, `In ${i + 1} → ${c.name || ('CH ' + (c.id + 1))}`,
            () => {
              // зоната клетка → снять вход; свободная → сделать её основным входом
              handlers.onPatchInput?.(c.id, on ? -1 : i);
            }));
          tr.appendChild(td);
        });
        rows.push(tr);
      }
      inPane.appendChild(table(hr, rows));
    }
  }

  // ---- BUSES ----
  const busPane = el('div', 'patch-pane');
  panes.buses = busPane;
  busPane.style.display = tab === 'buses' ? 'block' : 'none';
  {
    const bar = el('div', 'patch-bar');
    const mk = (label, fn) => { const b = el('button', 'patch-add', label); b.addEventListener('click', fn); return b; };
    bar.append(
      mk('+ Сабгруппа', () => handlers.onAddBus?.()),
      mk('+ FX', () => handlers.onAddFx?.()),
      el('span', 'patch-hint', `${chans.length} канала × ${buses.length} сабгрупп`)
    );
    busPane.appendChild(bar);

    if (!buses.length) busPane.appendChild(el('div', 'patch-empty', 'Нет сабгрупп — нажмите + Сабгруппа.'));
    else {
      const hr = el('tr');
      hr.appendChild(el('th', 'rowlbl', 'CH \\ BUS'));
      buses.forEach(b => hr.appendChild(colHead(b.name || ('BUS ' + (b.id + 1)), 'SG',
        () => handlers.onRemoveBus?.(b.id))));
      const rows = chans.map(c => {
        const tr = el('tr');
        tr.appendChild(el('td', 'rowlbl', c.name || ('CH ' + (c.id + 1))));
        buses.forEach(b => {
          const td = el('td');
          const on = c.group === b.id;
          td.appendChild(xpt(on, `${c.name || ('CH ' + (c.id + 1))} → ${b.name || ('BUS ' + (b.id + 1))}`,
            () => handlers.onAssign?.(c.id, on ? -1 : b.id)));
          tr.appendChild(td);
        });
        return tr;
      });
      busPane.appendChild(table(hr, rows));
    }

    // --- Посылы: каналы × AUX / FX (уровень + pre) ---
    const sends = el('div', 'patch-sends');
    sends.appendChild(el('h4', 'patch-h', 'Посылы в AUX / FX'));
    const targets = [
      ...auxes.map(a => ({ kind: 'aux', id: a.id, label: a.name || ('AUX ' + (a.id + 1)), pre: true })),
      ...fx.map(f => ({ kind: 'fx', id: f.id, label: f.name || ('FX ' + (f.id + 1)), pre: false })),
    ];
    if (!targets.length) {
      sends.appendChild(el('div', 'patch-empty', 'Нет AUX/FX — создайте в кнопках выше.'));
    } else {
      const hr = el('tr');
      hr.appendChild(el('th', 'rowlbl', 'CH \\ SEND'));
      targets.forEach(t => {
        hr.appendChild(colHead(t.label, t.kind === 'aux' ? 'AUX' : 'FX',
          t.kind === 'aux' ? () => handlers.onRemoveAux?.(t.id) : () => handlers.onRemoveFx?.(t.id)));
      });
      const rows = chans.map(c => {
        const tr = el('tr');
        tr.appendChild(el('td', 'rowlbl', c.name || ('CH ' + (c.id + 1))));
        targets.forEach(t => {
          const td = el('td', 'send-cell');
          const cur = (c.sends || []).find(s =>
            s.kind === t.kind && s.id === t.id);
          const level = cur ? cur.level : -200;
          const off = level <= -100;
          const inp = el('input', 'send-lvl');
          inp.type = 'number'; inp.min = '-60'; inp.max = '6'; inp.step = '0.5';
          inp.value = off ? '-60' : String(level);
          inp.title = 'Уровень посыла, дБ (низ = выкл)';
          const fire = () => {
            const v = Math.max(-60, Math.min(6, Number(inp.value)));
            handlers.onSend?.(c.id, t.kind, t.id, v, t.pre, panInp ? Number(panInp.value) : 0);
          };
          inp.addEventListener('change', fire);
          td.appendChild(inp);

          // Панорама посыла — только для AUX, только если AUX стерео.
          // (в моно-AUX игнорируется движком, поэтому не показываем)
          const tgt = t.kind === 'aux' ? auxes.find(a => a.id === t.id) : null;
          let panInp = null;
          if (tgt && tgt.stereo) {
            panInp = el('input', 'send-lvl');
            panInp.type = 'number'; panInp.min = '-1'; panInp.max = '1';
            panInp.step = '0.1';
            panInp.value = cur && cur.pan != null ? String(cur.pan) : '0';
            panInp.title = 'Панорама посыла (L−1 … R+1)';
            panInp.addEventListener('change', fire);
            td.appendChild(panInp);
          }
          tr.appendChild(td);
        });
        return tr;
      });
      sends.appendChild(table(hr, rows));
    }
    busPane.appendChild(sends);
  }

  // ---- OUT ----
  const outPane = el('div', 'patch-pane');
  panes.out = outPane;
  outPane.style.display = tab === 'out' ? 'block' : 'none';
  {
    const bar = el('div', 'patch-bar');
    const p11 = el('button', 'patch-add', 'PATCH 1:1');
    p11.addEventListener('click', async () => {
      for (const o of outs) await handlers.onOutputSet?.(o.id, 0, true);
      handlers.onRefresh?.();
    });
    bar.append(p11, el('span', 'patch-hint', `${outs.length} вых. × источники`));
    const addAux = el('button', 'patch-add', '+ AUX');
    addAux.addEventListener('click', () => handlers.onAddAux?.());
    bar.append(addAux);
    outPane.appendChild(bar);

    if (!outs.length) outPane.appendChild(el('div', 'patch-empty', 'Нет выходов.'));
    else {
      const hr = el('tr');
      hr.appendChild(el('th', 'rowlbl', 'SRC \\ OUT'));
      outs.forEach(o => hr.appendChild(colHead('OUT ' + (o.id + 1), 'phys ' + ((o.phys ?? o.id) + 1))));
      // Источники: MasterL, MasterR, шины, AUX.
      const srcs = [
        { s: 0, label: 'MASTER L' },
        { s: 1, label: 'MASTER R' },
        ...buses.map(b => ({ s: 2 + b.id, label: b.name || ('BUS ' + (b.id + 1)) })),
        ...auxes.map(a => ({ s: 2 + (d.numBusSrc || 16) + a.id, label: a.name || ('AUX ' + (a.id + 1)) })),
      ];
      const rows = srcs.map(src => {
        const tr = el('tr');
        tr.appendChild(el('td', 'rowlbl', src.label));
        outs.forEach(o => {
          const td = el('td');
          const on = (o.enabled && o.enabled[src.s]) === 1;
          td.appendChild(xpt(on, `${src.label} → OUT ${o.id + 1}`,
            () => handlers.onOutputSet?.(o.id, src.s, !on)));
          tr.appendChild(td);
        });
        return tr;
      });
      outPane.appendChild(table(hr, rows));
    }
  }

  root.append(tabs, inPane, busPane, outPane);
  return root;
}
