/* ==========================================================================
   MIX.G — панель пресетов плагина (для слота в EDIT).

   Пресет — снимок слота (параметры ядра + сайдчейн + состояние CLAP),
   хранится файлами на движке (~/.config/mixg/presets/<type>/<name>.json).

   API: api.presetsList(type), api.presetSave({kind,ch,slot,type,name}),
        api.presetLoad({kind,ch,slot,type,name}), api.presetRemove(type,name).

   Панель: [Пресет ▾ список] [Сохранить] [× Удалить]
   ========================================================================== */
import { el } from './native-controls.js';
import { api } from './api-client.js';

/**
 * @param {object} o
 * @param {string} o.type     slot.type (нативный — "eq8", CLAP — "clap:<path>:<id>")
 * @param {string} o.kind     strip|bus|aux|fx|master
 * @param {number} o.ch       индекс сущности
 * @param {number} o.slotIdx  индекс слота
 * @param {() => void} [o.onLoaded]  после успешной загрузки пресета
 * @param {(msg:string) => void} [o.toast]
 */
export function makePresetBar({ type, kind, ch, slotIdx, onLoaded, toast }) {
  const bar = el('div', 'slot-presets');
  const lbl = el('span', 'preset-lbl', 'Пресет');
  const sel = el('select', 'preset-sel');
  sel.title = 'Пресет плагина';

  const btnSave = el('button', 'preset-btn', 'Сохранить');
  btnSave.title = 'Сохранить текущие настройки плагина как пресет';
  const btnDel = el('button', 'preset-btn preset-del', '×');
  btnDel.title = 'Удалить выбранный пресет';

  // Строка ввода имени (появляется по «Сохранить»)
  const rowSave = el('div', 'preset-save-row');
  const nameIn = el('input', 'preset-name');
  nameIn.placeholder = 'Имя пресета…';
  nameIn.spellcheck = false;
  const btnOk = el('button', 'preset-btn preset-ok', 'OK');
  const btnCancel = el('button', 'preset-btn', 'Отмена');
  rowSave.append(nameIn, btnOk, btnCancel);
  rowSave.style.display = 'none';

  const say = (msg) => (toast ? toast(msg) : null);

  const rebuildOptions = (names, current) => {
    sel.innerHTML = '';
    const o0 = el('option', null, '—');
    o0.value = '';
    sel.appendChild(o0);
    for (const n of names) {
      const o = el('option', null, n);
      o.value = n;
      if (n === current) o.selected = true;
      sel.appendChild(o);
    }
  };

  const refreshList = async (current) => {
    try {
      const r = await api.presetsList(type);
      rebuildOptions((r?.presets || []).map(p => p.name), current);
    } catch (e) {
      sel.innerHTML = '';
      const o0 = el('option', null, '—');
      o0.value = '';
      sel.appendChild(o0);
    }
  };

  // Загрузка пресета по выбору в списке.
  sel.addEventListener('change', async () => {
    const name = sel.value;
    if (!name) return;
    try {
      await api.presetLoad({ kind, ch, slot: slotIdx, type, name });
      say(`Пресет «${name}» загружен`);
      if (onLoaded) onLoaded();
    } catch (e) {
      say('Пресет не загружен: ' + e.message);
    }
  });

  btnDel.addEventListener('click', async () => {
    const name = sel.value;
    if (!name) { say('Выберите пресет для удаления'); return; }
    try {
      await api.presetRemove(type, name);
      say(`Пресет «${name}» удалён`);
      await refreshList('');
    } catch (e) {
      say('Удаление не удалось: ' + e.message);
    }
  });

  btnSave.addEventListener('click', () => {
    rowSave.style.display = '';
    nameIn.value = sel.value || '';
    nameIn.focus();
    nameIn.select();
  });
  btnCancel.addEventListener('click', () => { rowSave.style.display = 'none'; });

  const doSave = async () => {
    const name = nameIn.value.trim();
    if (!name) { say('Введите имя пресета'); nameIn.focus(); return; }
    try {
      await api.presetSave({ kind, ch, slot: slotIdx, type, name });
      say(`Пресет «${name}» сохранён`);
      rowSave.style.display = 'none';
      await refreshList(name);
    } catch (e) {
      say('Не сохранилось: ' + e.message);
    }
  };
  btnOk.addEventListener('click', doSave);
  nameIn.addEventListener('keydown', (e) => {
    if (e.key === 'Enter') { e.preventDefault(); doSave(); }
    else if (e.key === 'Escape') { e.preventDefault(); rowSave.style.display = 'none'; }
  });

  bar.append(lbl, sel, btnSave, btnDel);
  // Обёртка: панель + раскрывающаяся строка имени.
  const wrap = el('div', 'slot-presets-wrap');
  wrap.append(bar, rowSave);
  refreshList('');
  return wrap;
}
