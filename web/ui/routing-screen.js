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
export function renderRouting({ data, handlers = {}, tab = 'in', hideBuses = false, onTab = null }) {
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
  const TAB_DEFS = hideBuses ? [['in', 'IN'], ['out', 'OUT']] : [['in', 'IN'], ['buses', 'BUSES'], ['out', 'OUT']];
  TAB_DEFS.forEach(([k, lbl]) => {
    const b = el('button', 'patch-tab' + (k === tab ? ' active' : ''), lbl);
    b.dataset.pt = k;
    b.addEventListener('click', () => {
      tabs.querySelectorAll('.patch-tab').forEach(x => x.classList.toggle('active', x.dataset.pt === k));
      Object.entries(panes).forEach(([pk, p]) => { p.style.display = pk === k ? 'block' : 'none'; });
      if (onTab) onTab(k);
    });
    tabs.appendChild(b);
  });

  // ---- IN ----
  // Как в референсе: СТРОКИ — каналы, КОЛОНКИ — входы (физ. + виртуальные
  // плеера). Моно-канал — одна строка, стерео — блок на две строки L / R:
  //   строка L — крест выбора ЛЕВОГО входа канала (c.input);
  //   строка R — крест выбора ПРАВОГО входа канала (c.inputR; -1 = нет).
  // Кресты L и R независимы: пару можно не делать соседней (как в матрице).
  const inPane = el('div', 'patch-pane');
  panes.in = inPane;
  inPane.style.display = tab === 'in' ? 'block' : 'none';
  {
    const bar = el('div', 'patch-bar');
    const plCh = d.playerChannels || 0;
    const plBase = d.playerBase || 1000;
    const totalIn = nIn + (plCh > 0 ? plCh : 0);
    bar.append(el('span', 'patch-hint', `${nIn} вх.` + (plCh ? ` + плеер ${plCh} кан.` : '') + ` × ${chans.length} кан.`));
    if (handlers.onAddChannelMono) {
      const bm = el('button', 'patch-add', '+MONO');
      bm.addEventListener('click', () => handlers.onAddChannelMono());
      const bs = el('button', 'patch-add', '+STEREO');
      bs.addEventListener('click', () => handlers.onAddChannelStereo());
      bar.append(bm, bs);
    }
    inPane.appendChild(bar);
    {
      // Колонки — входы: сначала физические, затем виртуальные плеера.
      const inCols = [];
      for (let i = 0; i < nIn; ++i) inCols.push({ idx: i, label: 'In ' + (i + 1), isPlayer: false });
      for (let k = 0; k < plCh; ++k) inCols.push({ idx: plBase + k, label: 'Пл.' + (k + 1), isPlayer: true });

      const hr = el('tr');
      hr.appendChild(el('th', 'rowlbl', 'CH \\ IN'));
      hr.appendChild(el('th', 'in-sub-h', 'L/R'));   // колонка подстрок L/R стерео-каналов
      inCols.forEach(col => hr.appendChild(colHead(col.label,
        col.isPlayer ? 'плеер' : 'физ', null)));

      const rows = [];

      // Ячейка-крест входа col для канала c.
      // get()/set(inp) — свойство модели (L: input / R: inputR).
      const xcell = (c, col, nm, get, set, suffix) => {
        const td = el('td');
        const on = get() === col.idx;
        td.appendChild(xpt(on, `${col.label} → ${nm}${suffix}`,
          () => set(on ? -1 : col.idx)));
        return td;
      };

      chans.forEach(c => {
        const nm = c.name || ('CH ' + (c.id + 1));
        const inR = c.input_r;
        if (!c.stereo) {
          const tr = el('tr');
          tr.appendChild(el('td', 'rowlbl', nm, ''));
          tr.appendChild(el('td', 'in-sub-sp'));   // пусто под L/R
          inCols.forEach(col => tr.appendChild(xcell(c, col, nm,
            () => c.input, (v) => handlers.onPatchInput?.(c.id, v), '')));
          rows.push(tr);
          return;
        }
        // Стерео-канал — две подстроки L/R под общим именем (rowspan 2).
        // Раскладка: строка L — имя(rowSpan=2) + L + 17 входов (19 ячеек),
        //            строка R — R + 17 входов (18 ячеек; место имени закрыто
        //            rowSpan). Итого таблица одна, без лишних колонок.
        const chanTd = el('td', 'rowlbl in-chan');
        chanTd.rowSpan = 2;
        chanTd.textContent = nm;
        const ltr = el('tr');
        const rtr = el('tr');
        ltr.appendChild(chanTd);           // 1-я колонка (rowSpan 2)
        ltr.appendChild(el('td', 'rowlbl in-sub', 'L'));
        // Строка R: место имени закрыто rowSpan'ом → первая видимая ячейка
        // это колонка L/R (подпись R).
        rtr.appendChild(el('td', 'rowlbl in-sub', 'R'));
        inCols.forEach(col => {
          ltr.appendChild(xcell(c, col, nm,
            () => c.input, (v) => handlers.onPatchInput?.(c.id, v), ' L'));
          rtr.appendChild(xcell(c, col, nm,
            () => inR, (v) => handlers.onPatchInputR?.(c.id, v), ' R'));
        });
        rows.push(ltr, rtr);
      });

      inPane.appendChild(table(hr, rows));
      if (!chans.length) inPane.appendChild(el('div', 'patch-empty', 'Каналов нет — создайте «+MONO» или «+STEREO» вверху, затем поставьте кросс-поинт.'));
      if (totalIn === 0) inPane.appendChild(el('div', 'patch-empty', 'Устройство не открыто и плеер пуст — входов нет.'));
    }
  }

  // ---- BUSES (скрывается в Settings→ROUTING через hideBuses) ----
  let busPane = null;
  if (!hideBuses) {
  busPane = el('div', 'patch-pane');
  panes.buses = busPane;
  busPane.style.display = tab === 'buses' ? 'block' : 'none';
  {
    const bar = el('div', 'patch-bar');
    bar.append(el('span', 'patch-hint', `${chans.length} канала × ${buses.length} сабгрупп`));
    busPane.appendChild(bar);

    if (!buses.length) busPane.appendChild(el('div', 'patch-empty', 'Нет сабгрупп — создайте в «+SUBGROUP» вверху.'));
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

    // --- Посылы: источники × AUX / FX ---
    // Правило маршрутизации:
    //   канал → AUX, FX
    //   сабгруппа → AUX (только)
    //   FX → AUX (только)
    //   AUX → никуда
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
      hr.appendChild(el('th', 'rowlbl', 'SRC \ SEND'));
      targets.forEach(t => {
        hr.appendChild(colHead(t.label, t.kind === 'aux' ? 'AUX' : 'FX',
          t.kind === 'aux' ? () => handlers.onRemoveAux?.(t.id) : () => handlers.onRemoveFx?.(t.id)));
      });

      // Строки-источники: MASTER (в AUX-матрицу = post-master), затем каналы,
      // списки, FX.
      const srcRows = [
        { srcKind: 'master', src: { id: 0 }, label: 'MASTER', sends: [], allowFx: false },
        ...chans.map(c => ({ srcKind: 'strip', src: c, label: c.name || ('CH ' + (c.id + 1)), sends: c.sends || [], allowFx: true })),
        ...buses.map(b => ({ srcKind: 'bus', src: b, label: b.name || ('BUS ' + (b.id + 1)), sends: b.sends || [], allowFx: false })),
        ...fx.map(f => ({ srcKind: 'fx', src: f, label: f.name || ('FX ' + (f.id + 1)), sends: f.sends || [], allowFx: false })),
      ];

      const mkCell = (src, t, td) => {
        // --- МАСТЕР → матрица: для AUX это «режим матрицы» (post-master:
        // AUX питается сигналом мастера, обрабатывается после него).
        // В FX мастер послать нельзя.
        if (src.srcKind === 'master') {
          if (t.kind !== 'aux') {
            td.appendChild(el('span', 'send-na', '—'));
            td.title = 'Мастер можно послать только в AUX (режим матрицы)';
            return;
          }
          const a = auxes.find(x => x.id === t.id);
          const on = !!(a && a.post_master);
          const b = el('button', 'xpt' + (on ? ' on' : ''), on ? 'M' : '·');
          b.title = 'Мастер → матрица (AUX в режиме post-master): ' + (on ? 'вкл' : 'выкл');
          b.addEventListener('click', () => handlers.onMasterToAux?.(t.id, !on));
          td.appendChild(b);
          return;
        }
        // Запрещённые сочетания: сабгруппа/FX → FX (только AUX).
        if (t.kind === 'fx' && src.srcKind !== 'strip') {
          td.appendChild(el('span', 'send-na', '—'));
          td.title = 'В FX можно послать только канал';
          return;
        }
        const cur = (src.sends || []).find(s =>
          s.kind === t.kind && s.id === t.id);
        const level = cur ? cur.level : -200;
        const off = level <= -100;
        const inp = el('input', 'send-lvl');
        inp.type = 'number'; inp.min = '-60'; inp.max = '6'; inp.step = '0.5';
        inp.value = off ? '-60' : String(level);
        inp.title = 'Уровень посыла, дБ (низ = выкл)';
        let panInp = null;
        const fire = () => {
          const v = Math.max(-60, Math.min(6, Number(inp.value)));
          handlers.onSend?.(src.srcKind, src.src.id, t.kind, t.id, v, t.pre, panInp ? Number(panInp.value) : 0);
        };
        inp.addEventListener('change', fire);
        td.appendChild(inp);

        // Панорама посыла — только для AUX, только если AUX стерео.
        const tgt = t.kind === 'aux' ? auxes.find(a => a.id === t.id) : null;
        if (tgt && tgt.stereo) {
          panInp = el('input', 'send-lvl');
          panInp.type = 'number'; panInp.min = '-1'; panInp.max = '1';
          panInp.step = '0.1';
          panInp.value = cur && cur.pan != null ? String(cur.pan) : '0';
          panInp.title = 'Панорама посыла (L−1 … R+1)';
          panInp.addEventListener('change', fire);
          td.appendChild(panInp);
        }
      };

      // Группировка по типу источника: разделительная строка-подпись.
      const rows = [];
      let lastKind = null;
      srcRows.forEach(src => {
        if (src.srcKind !== lastKind) {
          lastKind = src.srcKind;
          const hdr = el('tr', 'send-grp');
          const td = el('td', 'rowlbl');
          td.textContent = src.srcKind === 'master' ? 'Мастер'
            : src.srcKind === 'strip' ? 'Каналы'
            : src.srcKind === 'bus' ? 'Сабгруппы' : 'FX';
          hdr.appendChild(td);
          targets.forEach(() => hdr.appendChild(el('td', 'send-grp-td')));
          rows.push(hdr);
        }
        const tr = el('tr');
        tr.appendChild(el('td', 'rowlbl', src.label));
        targets.forEach(t => {
          const td = el('td', 'send-cell');
          mkCell(src, t, td);
          tr.appendChild(td);
        });
        rows.push(tr);
      });
      if (!rows.length) sends.appendChild(el('div', 'patch-empty', 'Нет источников для посылов.'));
      else sends.appendChild(table(hr, rows));
    }
    busPane.appendChild(sends);
  }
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
    outPane.appendChild(bar);

    if (!outs.length) {
      outPane.appendChild(el('div', 'patch-empty',
        'Нет выходов — карта не открыта или нет каналов выхода.'));
    } else {
      const hr = el('tr');
      hr.appendChild(el('th', 'rowlbl', 'SRC \\ OUT'));
      hr.appendChild(el('th', 'in-sub-h', 'L/R'));
      outs.forEach(o => hr.appendChild(colHead('OUT ' + (o.id + 1), 'phys ' + ((o.phys ?? o.id) + 1))));
      // Источники: MasterL, MasterR, шины, AUX.
      // Индексы: PlanMatrix.h: 0/1 master, 2+2b/2+2b+1 — шины L/R,
      // 2+2B+2a / 2+2B+2a+1 — AUX L/R, последний — моно-мастер.
      const nb = d.numBusSrc || 16, na = d.numAuxSrc || 16;
      const baseAux = 2 + 2 * nb;
      const monoMaster = baseAux + 2 * na;
      // Стерео-источник (шина/стерео-AUX) — блок из двух строк L / R под
      // общим именем (rowSpan 2), как стерео-каналы в IN. Моно-источник — одна
      // строка (слот L = единственный буфер).
      const srcs = [
        { s: 0, label: 'MASTER L' },
        { s: 1, label: 'MASTER R' },
        ...buses.map(b => ({ label: b.name || ('BUS ' + (b.id + 1)), sl: 2 + 2 * b.id, sr: 2 + 2 * b.id + 1 })),
        ...auxes.map(a => a.stereo
          ? { label: a.name || ('AUX ' + (a.id + 1)), sl: baseAux + 2 * a.id, sr: baseAux + 2 * a.id + 1 }
          : { s: baseAux + 2 * a.id, label: a.name || ('AUX ' + (a.id + 1)) }),
        { s: monoMaster, label: 'MONO (M/C)' },
      ];
      const mkRow = (label, s, suffix) => {
        const tr = el('tr');
        tr.appendChild(el('td', 'rowlbl', suffix ? `${label} ${suffix}` : label));
        if (suffix == null) tr.appendChild(el('td', 'in-sub-sp'));
        outs.forEach(o => {
          const td = el('td');
          const on = (o.enabled && o.enabled[s]) === 1;
          td.appendChild(xpt(on, `${label}${suffix ? ' ' + suffix : ''} → OUT ${o.id + 1}`,
            () => handlers.onOutputSet?.(o.id, s, !on)));
          tr.appendChild(td);
        });
        return tr;
      };
      const rows = [];
      srcs.forEach(src => {
        if (src.sl != null) {
          // Стерео-источник: две строки L/R, имя — rowSpan 2.
          const nameTd = el('td', 'rowlbl in-chan');
          nameTd.rowSpan = 2;
          nameTd.textContent = src.label;
          const ltr = el('tr');
          const rtr = el('tr');
          ltr.appendChild(nameTd);
          ltr.appendChild(el('td', 'rowlbl in-sub', 'L'));
          // строка R: колонка L/R — это подпись R (как у стерео-каналов в IN)
          rtr.appendChild(el('td', 'rowlbl in-sub', 'R'));
          outs.forEach(o => {
            const tdL = el('td');
            const onL = (o.enabled && o.enabled[src.sl]) === 1;
            tdL.appendChild(xpt(onL, `${src.label} L → OUT ${o.id + 1}`,
              () => handlers.onOutputSet?.(o.id, src.sl, !onL)));
            ltr.appendChild(tdL);
            const tdR = el('td');
            const onR = (o.enabled && o.enabled[src.sr]) === 1;
            tdR.appendChild(xpt(onR, `${src.label} R → OUT ${o.id + 1}`,
              () => handlers.onOutputSet?.(o.id, src.sr, !onR)));
            rtr.appendChild(tdR);
          });
          rows.push(ltr, rtr);
        } else {
          rows.push(mkRow(src.label, src.s));
        }
      });
      outPane.appendChild(table(hr, rows));
    }
  }

  root.append(tabs, inPane);
  if (busPane) root.append(busPane);
  root.append(outPane);
  return root;
}
