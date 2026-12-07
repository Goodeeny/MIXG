/* ==========================================================================
   MIX.G — форма АЧХ ОДНОЙ полосы эквалайзера (общая для EQ8 и LSP PEQ).

   Рисуем не только суммарную кривую, но и вклад каждой полосы — как в
   оригинальных плагинах (LSP/FabFilter/Pro-Q): тонкая линия формы фильтра
   в цвете полосы. Формулы — RBJ/APO biquad (совпадают с тем, что считают
   EQ8 и lsp-dsp-units для APO-типов).

   Типы (единый enum, чтобы UI мог мапить свои селекторы):
     0 Peak, 1 LowShelf, 2 HighShelf, 3 HiPass, 4 LoPass, 5 Notch, 6 BandPass,
     7 AllPass
   Возвращает |H(f)| в дБ на частоте f.
   ========================================================================== */

function coeffs(type, sr, freq, gainDb, q) {
  const PI = Math.PI;
  freq = Math.max(10, Math.min(freq, sr * 0.49));
  q = Math.max(0.05, q);
  const A  = Math.pow(10, gainDb / 40);
  const w0 = 2 * PI * freq / sr, cw = Math.cos(w0), sw = Math.sin(w0);
  const alpha = sw / (2 * q);
  let b0, b1, b2, a0, a1, a2;
  switch (type) {
    case 1: { // low shelf
      const sq = 2 * Math.sqrt(A) * alpha;
      a0 = (A+1)+(A-1)*cw+sq; a1 = -2*((A-1)+(A+1)*cw); a2 = (A+1)+(A-1)*cw-sq;
      b0 = A*((A+1)-(A-1)*cw+sq); b1 = 2*A*((A-1)-(A+1)*cw); b2 = A*((A+1)-(A-1)*cw-sq);
    } break;
    case 2: { // high shelf
      const sq = 2 * Math.sqrt(A) * alpha;
      a0 = (A+1)-(A-1)*cw+sq; a1 = 2*((A-1)-(A+1)*cw); a2 = (A+1)-(A-1)*cw-sq;
      b0 = A*((A+1)+(A-1)*cw+sq); b1 = -2*A*((A-1)+(A+1)*cw); b2 = A*((A+1)+(A-1)*cw-sq);
    } break;
    case 3: a0 = 1+alpha; a1 = -2*cw; a2 = 1-alpha; b0 = (1+cw)*0.5; b1 = -(1+cw); b2 = (1+cw)*0.5; break; // HP
    case 4: a0 = 1+alpha; a1 = -2*cw; a2 = 1-alpha; b0 = (1-cw)*0.5; b1 = 1-cw; b2 = (1-cw)*0.5; break;   // LP
    case 5: a0 = 1+alpha; a1 = -2*cw; a2 = 1-alpha; b0 = 1; b1 = -2*cw; b2 = 1; break;                     // Notch
    case 6: a0 = 1+alpha; a1 = -2*cw; a2 = 1-alpha; b0 = alpha; b1 = 0; b2 = -alpha; break;                // BandPass (0 dB peak)
    case 7: a0 = 1+alpha; a1 = -2*cw; a2 = 1-alpha; b0 = 1-alpha; b1 = -2*cw; b2 = 1+alpha; break;         // AllPass
    default: a0 = 1+alpha/A; a1 = -2*cw; a2 = 1-alpha/A; b0 = 1+alpha*A; b1 = -2*cw; b2 = 1-alpha*A;       // Peak
  }
  return { b0: b0/a0, b1: b1/a0, b2: b2/a0, a1: a1/a0, a2: a2/a0 };
}

/** |H(f)| одной biquad-полосы в дБ (по коэффициентам). */
export function bandMagDb(type, sr, freq, gainDb, q, f) {
  const c = coeffs(type, sr, freq, gainDb, q);
  const w = 2 * Math.PI * f / sr, cw = Math.cos(w), sw = Math.sin(w);
  const c2 = Math.cos(2 * w), s2 = Math.sin(2 * w);
  const nr = c.b0 + c.b1 * cw + c.b2 * c2, ni = c.b1 * sw + c.b2 * s2;
  const dr = 1 + c.a1 * cw + c.a2 * c2,       di = c.a1 * sw + c.a2 * s2;
  return 20 * Math.log10((Math.hypot(nr, ni) + 1e-12) / (Math.hypot(dr, di) + 1e-12));
}

/**
 * Массив дБ формы полосы по лог-сетке частот [f0..f1], n точек.
 * Возвращает Float32Array длиной n.
 */
export function bandCurve(type, sr, freq, gainDb, q, f0, f1, n) {
  const out = new Float32Array(n);
  const lgLo = Math.log(f0), lgHi = Math.log(f1);
  for (let i = 0; i < n; ++i) {
    const f = Math.exp(lgLo + (i / (n - 1)) * (lgHi - lgLo));
    out[i] = bandMagDb(type, sr, freq, gainDb, q, f);
  }
  return out;
}
