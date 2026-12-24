/* ==========================================================================
   MIX.G — клиент бинарного кадра метрок (см. src/net/MeterFrame.h).

   Раскладка (little-endian):
     u8 ver, u8 sections, u32 seq, u8 flags
     секции повторяются:
       u8 kind (0 strip,1 bus,2 aux,3 fx,4 master), u16 count
       записи count: u16 id, i16 dbL, i16 dbR, u8 rflags
       master (kind=4): count=1, без доп. полей
     если flags&1: в конце u8 kind=5, u16 bins, bins × u8 (dB+120)

   dB кодируется как int16 = round(db*100).
   ========================================================================== */

export const METER_KIND = { STRIP: 0, BUS: 1, AUX: 2, FX: 3, MASTER: 4, SPECTRUM: 5 };
const RFLAG_CLIP = 1;

function b64ToBytes(b64) {
  const bin = atob(b64);
  const n = bin.length;
  const out = new Uint8Array(n);
  for (let i = 0; i < n; ++i) out[i] = bin.charCodeAt(i);
  return out;
}

function decodeAsciiData(eventData) {
  // base64 ASCII строка -> байты
  return b64ToBytes(eventData.trim());
}

/** Разобрать один кадр (Uint8Array) в структуру для UI. */
export function decodeMeterFrame(bytes) {
  const dv = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  let o = 0;
  const u8 = () => dv.getUint8(o++);
  const u16 = () => { const v = dv.getUint16(o, true); o += 2; return v; };
  const i16 = () => { const v = dv.getInt16(o, true); o += 2; return v; };
  const u32 = () => { const v = dv.getUint32(o, true); o += 4; return v; };

  const ver = u8();
  if (ver !== 1) return null;
  const sections = u8();
  const seq = u32();
  const flags = u8();

  const out = { seq, strips: [], buses: [], auxes: [], fx: [], master: null, spectrum: null };

  for (let s = 0; s < sections; ++s) {
    const kind = u8();
    const count = u16();
    for (let i = 0; i < count; ++i) {
      const id = u16();
      const dbL = i16() / 100;
      const dbR = i16() / 100;
      const rf = u8();
      const rec = { id, dbL, dbR, db: Math.max(dbL, dbR), clip: !!(rf & RFLAG_CLIP) };
      // Флаг bit1: у strip — pre-fader дБ после rflags.
      if ((flags & 2) && kind === METER_KIND.STRIP) {
        const preL = i16() / 100;
        const preR = i16() / 100;
        rec.preL = preL; rec.preR = preR; rec.preDb = Math.max(preL, preR);
      }
      if (kind === METER_KIND.STRIP) out.strips.push(rec);
      else if (kind === METER_KIND.BUS) out.buses.push(rec);
      else if (kind === METER_KIND.AUX) out.auxes.push(rec);
      else if (kind === METER_KIND.FX) out.fx.push(rec);
      else if (kind === METER_KIND.MASTER) out.master = rec;
    }
  }

  if (flags & 1) {
    const kind = u8();
    if (kind === METER_KIND.SPECTRUM) {
      const bins = u16();
      const arr = new Float32Array(bins);
      for (let i = 0; i < bins; ++i) arr[i] = dv.getUint8(o++) - 120; // dB
      out.spectrum = arr;
    }
  }
  return out;
}

/**
 * Подписка на SSE-поток метрок. onFrame(decoded). Возвращает функцию стоп.
 * EventSource отдаёт текст `data: <base64>` — сами декодим в байты.
 * @param {string} url  например '/api/frames?hz=20'
 * @param {(f:object)=>void} onFrame
 * @param {(err:any)=>void} [onError]
 */
export function subscribeMeterFrames(url, onFrame, onError) {
  if (typeof EventSource === 'undefined') return null;
  const es = new EventSource(url);
  es.onmessage = (ev) => {
    try {
      const bytes = decodeAsciiData(ev.data);
      const f = decodeMeterFrame(bytes);
      if (f) onFrame(f);
    } catch (e) { /* битый кадр — пропускаем, следующий восстановит */ }
  };
  if (onError) es.onerror = onError;
  return () => es.close();
}
