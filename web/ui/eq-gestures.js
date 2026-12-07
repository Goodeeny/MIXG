/* ==========================================================================
   MIX.G — жесты на графике эквалайзера (общие для EQ8 и LSP PEQ).

   Жесты для мыши и сенсорного экрана:
     * один палец / мышь по точке — выбрать и перетаскивать:
       X → частота, Y → усиление;
     * ДВА пальца (pinch) — добротность Q: разводим/сводим пальцы →
       Q растёт/падает у полосы под первым пальцем (если не задели точку —
       у выделенной);
     * колесо мыши — Q полосы под курсором (или выделенной, если курсор
       не над точкой).

   Модуль не знает про поля параметров: вызывающий отдаёт колбэки
   hit(px,py) → {id}, onSelect(id), onDrag(id,px,py), onQ(id,q),
   qRange(id) → {min,max,value} | null, onChange().
   ========================================================================== */

/**
 * @param {HTMLCanvasElement} cv
 * @param {object} o
 *   hit(px,py) → {id} | null           — точка под указателем
 *   onSelect(id)                        — выбрана точка (pointerdown по точке)
 *   onDrag(id, px, py)                  — движение одним пальцем
 *   onQ(id, q)                          — новое Q (pinch / колесо)
 *   qRange(id) → {min,max,value} | null — диапазон Q для конкретной полосы
 *   onChange()                          — перерисовать после изменения
 *   hitRadius   — радиус захвата точки (px), по умолчанию 44 (палец)
 *   sens        — чувствительность pinch (1.0 = линейно по расстоянию)
 */
export function attachEqGestures(cv, o) {
  const sens = o.sens || 1.0;
  const hitRadius = o.hitRadius || 44;
  const localXY = (e) => {
    const r = cv.getBoundingClientRect();
    return { px: e.clientX - r.left, py: e.clientY - r.top };
  };
  const clampQ = (range, v) => Math.max(range.min, Math.min(range.max, v));

  // Активные указатели: pointerId → {px, py}.
  const touches = new Map();
  let dragId = null;             // id точки, которую тащим одним пальцем
  let pinch = null;              // { id, startDist, startQ }

  // Точка под курсором/пальцем (с расширенным радиусом для сенсора).
  const hitPoint = (px, py) => {
    const hit = o.hit && o.hit(px, py, hitRadius);
    return hit ? hit.id : null;
  };

  const beginPinch = () => {
    const pts = [...touches.values()];
    if (pts.length < 2) return;
    // Цель — полоса под первым пальцем; иначе выделенная (qRange(null)).
    let id = hitPoint(pts[0].px, pts[0].py);
    if (id == null) id = hitPoint(pts[1].px, pts[1].py);
    let range = (id != null) ? o.qRange(id) : o.qRange(null);
    if (!range) return;
    if (id == null) id = range.id;
    const dx = pts[0].px - pts[1].px, dy = pts[0].py - pts[1].py;
    const startDist = Math.max(1, Math.hypot(dx, dy));
    pinch = { id, startDist, startQ: range.value };
    dragId = null;
  };

  const onDown = (e) => {
    const { px, py } = localXY(e);
    touches.set(e.pointerId, { px, py });
    try { cv.setPointerCapture(e.pointerId); } catch { /* ignore */ }

    if (touches.size === 1) {
      const id = hitPoint(px, py);
      if (id != null) {
        dragId = id;
        o.onSelect && o.onSelect(id);
        o.onDrag && o.onDrag(id, px, py);   // точка встаёт под палец
        o.onChange && o.onChange();
      }
    } else {
      beginPinch();
    }
    e.preventDefault();
  };

  const onMoveEv = (e) => {
    if (!touches.has(e.pointerId)) return;
    const { px, py } = localXY(e);
    touches.set(e.pointerId, { px, py });
    e.preventDefault();

    // Pinch: два пальца → Q.
    if (touches.size >= 2 && pinch) {
      const pts = [...touches.values()];
      const dx = pts[0].px - pts[1].px, dy = pts[0].py - pts[1].py;
      const dist = Math.max(1, Math.hypot(dx, dy));
      const ratio = Math.max(0.05, dist / pinch.startDist);
      const range = o.qRange(pinch.id);
      if (range) {
        o.onQ && o.onQ(pinch.id, clampQ(range, pinch.startQ * Math.pow(ratio, sens)));
        o.onChange && o.onChange();
      }
      return;
    }
    // Один палец → перетаскивание точки.
    if (touches.size === 1 && dragId != null) {
      o.onDrag && o.onDrag(dragId, px, py);
      o.onChange && o.onChange();
    }
  };

  const onUp = (e) => {
    touches.delete(e.pointerId);
    try { cv.releasePointerCapture(e.pointerId); } catch { /* ignore */ }
    if (touches.size < 2) pinch = null;
    if (touches.size === 0) dragId = null;
  };

  // Колесо мыши → Q полосы под курсором (или выделенной).
  const onWheel = (e) => {
    const { px, py } = localXY(e);
    let id = hitPoint(px, py);
    let range = (id != null) ? o.qRange(id) : o.qRange(null);
    if (!range) return;   // нет цели — отдаём колесо странице (скролл)
    if (id == null) id = range.id;
    e.preventDefault();
    const factor = Math.pow(1.0025, -e.deltaY);   // вверх → Q растёт
    o.onQ && o.onQ(id, clampQ(range, range.value * factor));
    o.onChange && o.onChange();
  };

  cv.style.touchAction = 'none';
  cv.addEventListener('pointerdown', onDown);
  cv.addEventListener('pointermove', onMoveEv);
  cv.addEventListener('pointerup', onUp);
  cv.addEventListener('pointercancel', onUp);
  cv.addEventListener('wheel', onWheel, { passive: false });

  return () => {
    cv.removeEventListener('pointerdown', onDown);
    cv.removeEventListener('pointermove', onMoveEv);
    cv.removeEventListener('pointerup', onUp);
    cv.removeEventListener('pointercancel', onUp);
    cv.removeEventListener('wheel', onWheel);
  };
}
