// ZV-E10 Custom LUT 4-stage hardware ISP forward engine, binary ZVLOOK01 v2 codec,
// Adobe .cube parser, Sony .ARW embedded JPEG preview extractor, and CIEDE2000 evaluator.
// Mirrors training/pipeline_model.py + src/fl4_kmod/{module_fl4.c,dyn_look.h} bit-faithfully.
(function (root) {
  'use strict';

  const D = root.ZVE10_DATA || (typeof require === 'function' ? require('./zve10_data.js') : null);

  // Full-range BT.601 RGB <-> YCbCr
  const M_RGB2YCC = [
    [0.299000, 0.587000, 0.114000],
    [-0.168736, -0.331264, 0.500000],
    [0.500000, -0.418688, -0.081312],
  ];
  const M_YCC2RGB = invert3x3(M_RGB2YCC);

  const CHROMA_OUT_MAT = [
    [1.0, 1.402, 0.0],
    [1.0, -0.7141, -0.3441],
    [1.0, 0.0, 1.772],
  ];
  const CHROMA_OUT_INV = invert3x3(CHROMA_OUT_MAT);
  const REFERENCE_T = [-32, -32, -32, -32, 128, 128, 128, 128];

  const COMP_A0 = D.CHROMA_COMPAND_A[0], COMP_A1 = D.CHROMA_COMPAND_A[1];
  const COMP_K0 = D.CHROMA_COMPAND_K[0], COMP_K1 = D.CHROMA_COMPAND_K[1];
  const COMP_S0 = 0.5 / (Math.log1p((COMP_K0 / COMP_A0) * 0.5) / COMP_K0);
  const COMP_S1 = 0.5 / (Math.log1p((COMP_K1 / COMP_A1) * 0.5) / COMP_K1);

  const BUNDLE_ENTRY_V2 = 2204;
  const BUNDLE_ENTRY_V1 = 2156;
  const MAX_PACK_SLOTS = 18;

  // --- CRC32 (IEEE 802.3, matching zlib.crc32 & look_bundle.h) ---
  const CRC_TABLE = new Uint32Array(256);
  for (let i = 0; i < 256; i++) {
    let c = i;
    for (let b = 0; b < 8; b++) c = (c & 1) ? (0xedb88320 ^ (c >>> 1)) : (c >>> 1);
    CRC_TABLE[i] = c >>> 0;
  }
  function crc32(bytes, start = 0, end = bytes.length) {
    let c = 0xffffffff;
    for (let i = start; i < end; i++) {
      c = CRC_TABLE[(c ^ bytes[i]) & 0xff] ^ (c >>> 8);
    }
    return (c ^ 0xffffffff) >>> 0;
  }

  function invert3x3(m) {
    const a = m[0][0], b = m[0][1], c = m[0][2];
    const d = m[1][0], e = m[1][1], f = m[1][2];
    const g = m[2][0], h = m[2][1], k = m[2][2];
    const det = a * (e * k - f * h) - b * (d * k - f * g) + c * (d * h - e * g);
    const inv = 1.0 / det;
    return [
      [(e * k - f * h) * inv, (c * h - b * k) * inv, (b * f - c * e) * inv],
      [(f * g - d * k) * inv, (a * k - c * g) * inv, (c * d - a * f) * inv],
      [(d * h - e * g) * inv, (b * g - a * h) * inv, (a * e - b * d) * inv],
    ];
  }

  function clamp(v, lo, hi) {
    return v < lo ? lo : v > hi ? hi : v;
  }

  // --- Gamma axes & exact C integer resampling (sub0 -> still_sub1) ---
  function buildGammaAxisCodes(exps) {
    const starts = [0, 32, 64, 128, 256, 512, 1024, 2048, 4096];
    const widths = [32, 32, 64, 128, 256, 512, 1024, 2048, 4096];
    const out = new Int32Array(96);
    let p = 0;
    for (let s = 0; s < 9; s++) {
      const steps = 1 << exps[s];
      const step = widths[s] >> exps[s];
      for (let k = 1; k <= steps; k++) {
        const v = starts[s] + step * k;
        out[p++] = v > 8191 ? 8191 : v;
      }
    }
    return out;
  }

  const SUB0_CODES = buildGammaAxisCodes(D.DEFAULT_EXPONENTS);
  const SUB1_CODES = buildGammaAxisCodes(D.G0S1_EXPONENTS);
  const SUB0_AXIS = new Float64Array(96);
  const SUB1_AXIS = new Float64Array(96);
  for (let i = 0; i < 96; i++) {
    SUB0_AXIS[i] = (SUB0_CODES[i] * 256.0) / (128.0 * 16383.0);
    SUB1_AXIS[i] = (SUB1_CODES[i] * 256.0) / (128.0 * 16383.0);
  }

  function resampleGammaG0S1(srcY96) {
    const dst = new Int32Array(96);
    let j = 0, prev = 0;
    for (let i = 0; i < 96; i++) {
      const x = SUB1_CODES[i];
      while (j + 1 < 96 && SUB0_CODES[j] < x) j++;
      let y;
      if (x <= SUB0_CODES[0]) y = srcY96[0];
      else if (x >= SUB0_CODES[95]) y = srcY96[95];
      else if (SUB0_CODES[j] === x) y = srcY96[j];
      else {
        const x0 = SUB0_CODES[j - 1], x1 = SUB0_CODES[j];
        const y0 = srcY96[j - 1], y1 = srcY96[j];
        const dx = x1 - x0;
        y = dx ? (y0 + Math.floor(((y1 - y0) * (x - x0) + (dx >> 1)) / dx)) : y1;
      }
      if (y < prev) y = prev;
      if (y > 1023) y = 1023;
      dst[i] = y;
      prev = y;
    }
    return dst;
  }

  // Exact C zvc_tone_ordinate from src/fl4_kmod/dyn_look.h:98
  function zvcToneOrdinate(x, low, high, floor) {
    let y = x < 471
      ? x - ((low * ((x * (471 - x)) >> 8)) >> 4)
      : x + ((high * (((x - 471) * (1023 - x)) >> 8)) >> 4);
    if (y < 0) y = 0;
    else if (y > 1023) y = 1023;
    const n = (y * (1023 - floor) + 511) >>> 0;
    return (floor + ((n + 1 + (n >>> 10)) >>> 10)) | 0;
  }

  // --- Nonlinear companding for 5x9x9 grid (exact match to pipeline_model.py) ---
  function compressCb(c) {
    return (c < 0 ? -1 : 1) * (Math.log1p((COMP_K0 / COMP_A0) * Math.abs(c)) / COMP_K0);
  }
  function compressCr(c) {
    return (c < 0 ? -1 : 1) * (Math.log1p((COMP_K1 / COMP_A1) * Math.abs(c)) / COMP_K1);
  }
  function expandCb(z) {
    return (z < 0 ? -1 : 1) * (Math.expm1(COMP_K0 * Math.abs(z)) * (COMP_A0 / COMP_K0));
  }
  function expandCr(z) {
    return (z < 0 ? -1 : 1) * (Math.expm1(COMP_K1 * Math.abs(z)) * (COMP_A1 / COMP_K1));
  }

  function sampleGridTrilinear(gridFlat, y, cb, cr) {
    const u = clamp(y, 0.0, 1.0) * 4.0;
    const v = clamp(cb + 0.5, 0.0, 1.0) * 8.0;
    const w = clamp(cr + 0.5, 0.0, 1.0) * 8.0;
    const i0 = u >= 4.0 ? 3 : Math.floor(u);
    const j0 = v >= 8.0 ? 7 : Math.floor(v);
    const k0 = w >= 8.0 ? 7 : Math.floor(w);
    const du = u - i0, dv = v - j0, dw = w - k0;
    const u0 = 1.0 - du, v0 = 1.0 - dv, w0 = 1.0 - dw;

    const p000 = (i0 * 81 + j0 * 9 + k0) * 3;
    const p001 = p000 + 3;
    const p010 = p000 + 27;
    const p011 = p010 + 3;
    const p100 = p000 + 243;
    const p101 = p100 + 3;
    const p110 = p100 + 27;
    const p111 = p110 + 3;

    const w000 = u0 * v0 * w0, w001 = u0 * v0 * dw;
    const w010 = u0 * dv * w0, w011 = u0 * dv * dw;
    const w100 = du * v0 * w0, w101 = du * v0 * dw;
    const w110 = du * dv * w0, w111 = du * dv * dw;

    return [
      gridFlat[p000] * w000 + gridFlat[p001] * w001 + gridFlat[p010] * w010 + gridFlat[p011] * w011 +
      gridFlat[p100] * w100 + gridFlat[p101] * w101 + gridFlat[p110] * w110 + gridFlat[p111] * w111,
      gridFlat[p000 + 1] * w000 + gridFlat[p001 + 1] * w001 + gridFlat[p010 + 1] * w010 + gridFlat[p011 + 1] * w011 +
      gridFlat[p100 + 1] * w100 + gridFlat[p101 + 1] * w101 + gridFlat[p110 + 1] * w110 + gridFlat[p111 + 1] * w111,
      gridFlat[p000 + 2] * w000 + gridFlat[p001 + 2] * w001 + gridFlat[p010 + 2] * w010 + gridFlat[p011 + 2] * w011 +
      gridFlat[p100 + 2] * w100 + gridFlat[p101 + 2] * w101 + gridFlat[p110 + 2] * w110 + gridFlat[p111 + 2] * w111,
    ];
  }

  function decodeGridU32ToFlat(words405) {
    const flat = new Int8Array(405 * 3);
    const perm = D.PERM_405;
    for (let logical = 0; logical < 405; logical++) {
      const w = words405[perm[logical]] >>> 0;
      let a = (w >>> 16) & 127; if (a >= 64) a -= 128;
      let b = (w >>> 8) & 127;  if (b >= 64) b -= 128;
      let c = w & 127;          if (c >= 64) c -= 128;
      flat[logical * 3] = a;
      flat[logical * 3 + 1] = b;
      flat[logical * 3 + 2] = c;
    }
    return flat;
  }

  // --- Stage primitives for single RGB triple ---
  function applyGammaScalar(v, gammaY96, axis96) {
    if (v <= 0.0) return 0.0;
    if (v >= axis96[95]) return gammaY96[95] / 1023.0;
    if (v <= axis96[0]) return (v / axis96[0]) * (gammaY96[0] / 1023.0);
    // Binary search in 96-element sorted axis
    let lo = 0, hi = 95;
    while (lo + 1 < hi) {
      const mid = (lo + hi) >> 1;
      if (axis96[mid] <= v) lo = mid;
      else hi = mid;
    }
    const t = (v - axis96[lo]) / (axis96[hi] - axis96[lo]);
    return (gammaY96[lo] + t * (gammaY96[hi] - gammaY96[lo])) / 1023.0;
  }

  function applyChromaPixel(r, g, b, coef8) {
    const w0 = D.CHROMA_LUMA_WEIGHTS[0] / 64.0;
    const w1 = D.CHROMA_LUMA_WEIGHTS[1] / 64.0;
    const w2 = D.CHROMA_LUMA_WEIGHTS[2] / 64.0;
    const lum = w0 * r + w1 * g + w2 * b;
    const rg = r - g;
    const bg = b - g;
    const s0 = coef8[0] / 256.0, s1 = coef8[1] / 256.0, s2 = coef8[2] / 256.0, s3 = coef8[3] / 256.0;
    const g0 = coef8[4] / 128.0, g1 = coef8[5] / 128.0, g2 = coef8[6] / 128.0, g3 = coef8[7] / 128.0;
    let cr = rg + (bg < 0.0 ? s1 : s3) * bg;
    let cb = bg + (rg < 0.0 ? s2 : s0) * rg;
    cr = clamp(cr * (cr < 0.0 ? g2 : g0), -0.5, 0.5);
    cb = clamp(cb * (cb < 0.0 ? g1 : g3), -0.5, 0.5);
    return [
      clamp(lum + 1.402 * cr, 0.0, 1.0),
      clamp(lum - 0.7141 * cr - 0.3441 * cb, 0.0, 1.0),
      clamp(lum + 1.772 * cb, 0.0, 1.0),
    ];
  }

  function applyGridPixel(r, g, b, gridFlat) {
    const y = M_RGB2YCC[0][0] * r + M_RGB2YCC[0][1] * g + M_RGB2YCC[0][2] * b;
    const cb = M_RGB2YCC[1][0] * r + M_RGB2YCC[1][1] * g + M_RGB2YCC[1][2] * b;
    const cr = M_RGB2YCC[2][0] * r + M_RGB2YCC[2][1] * g + M_RGB2YCC[2][2] * b;
    const zcb = compressCb(cb);
    const zcr = compressCr(cr);
    const d = sampleGridTrilinear(gridFlat, y, zcb * COMP_S0, zcr * COMP_S1);
    const oy = y + d[0] / 256.0;
    const ocb = expandCb(zcb + d[1] / 256.0);
    const ocr = expandCr(zcr + d[2] / 256.0);
    return [
      clamp(M_YCC2RGB[0][0] * oy + M_YCC2RGB[0][1] * ocb + M_YCC2RGB[0][2] * ocr, 0.0, 1.0),
      clamp(M_YCC2RGB[1][0] * oy + M_YCC2RGB[1][1] * ocb + M_YCC2RGB[1][2] * ocr, 0.0, 1.0),
      clamp(M_YCC2RGB[2][0] * oy + M_YCC2RGB[2][1] * ocb + M_YCC2RGB[2][2] * ocr, 0.0, 1.0),
    ];
  }

  // --- Pre-inverted 33^3 ST sRGB -> base_linear table (cached once!) ---
  let CACHED_BASE_LINEAR_33 = null;
  function getBaseLinear33() {
    if (CACHED_BASE_LINEAR_33) return CACHED_BASE_LINEAR_33;
    const N = 33;
    const total = N * N * N;
    const out = new Float64Array(total * 3);

    // Unique monotonic STOCK_GAMMA inverse lookup
    const uniqY = [0.0], uniqX = [0.0];
    let lastY = 0.0;
    for (let i = 0; i < 96; i++) {
      const yn = D.STOCK_GAMMA[i] / 1023.0;
      if (yn > lastY) {
        uniqY.push(yn);
        uniqX.push(SUB0_AXIS[i]);
        lastY = yn;
      }
    }
    function invertStockGamma(v) {
      if (v <= 0.0) return 0.0;
      if (v >= uniqY[uniqY.length - 1]) return uniqX[uniqX.length - 1];
      let lo = 0, hi = uniqY.length - 1;
      while (lo + 1 < hi) {
        const mid = (lo + hi) >> 1;
        if (uniqY[mid] <= v) lo = mid;
        else hi = mid;
      }
      const t = (v - uniqY[lo]) / (uniqY[hi] - uniqY[lo]);
      return uniqX[lo] + t * (uniqX[hi] - uniqX[lo]);
    }

    const stGrid = D.ST_GRID_405x3_FLAT;
    const stCoef = D.ST_SEED_COEF;
    const s0 = stCoef[0] / 256.0, s1 = stCoef[1] / 256.0, s2 = stCoef[2] / 256.0, s3 = stCoef[3] / 256.0;
    const g0 = Math.max(stCoef[4] / 128.0, 1e-4);
    const g1 = Math.max(stCoef[5] / 128.0, 1e-4);
    const g2 = Math.max(stCoef[6] / 128.0, 1e-4);
    const g3 = Math.max(stCoef[7] / 128.0, 1e-4);
    const w0 = D.CHROMA_LUMA_WEIGHTS[0] / 64.0;
    const w2 = D.CHROMA_LUMA_WEIGHTS[2] / 64.0;
    const invStMat = invert3x3([
      [D.ST_SEED_MATRIX_Q10[0] / 1024.0, D.ST_SEED_MATRIX_Q10[1] / 1024.0, D.ST_SEED_MATRIX_Q10[2] / 1024.0],
      [D.ST_SEED_MATRIX_Q10[3] / 1024.0, D.ST_SEED_MATRIX_Q10[4] / 1024.0, D.ST_SEED_MATRIX_Q10[5] / 1024.0],
      [D.ST_SEED_MATRIX_Q10[6] / 1024.0, D.ST_SEED_MATRIX_Q10[7] / 1024.0, D.ST_SEED_MATRIX_Q10[8] / 1024.0],
    ]);

    const srArr = [s0, s2], sbArr = [s3, s1];
    let idx = 0;
    for (let bi = 0; bi < N; bi++) {
      const bIn = bi / 32.0;
      for (let gi = 0; gi < N; gi++) {
        const gIn = gi / 32.0;
        for (let ri = 0; ri < N; ri++) {
          const rIn = ri / 32.0;
          // 1. Invert ST 3D grid (12 fixed-point iterations)
          const yOut = M_RGB2YCC[0][0] * rIn + M_RGB2YCC[0][1] * gIn + M_RGB2YCC[0][2] * bIn;
          const cbOut = M_RGB2YCC[1][0] * rIn + M_RGB2YCC[1][1] * gIn + M_RGB2YCC[1][2] * bIn;
          const crOut = M_RGB2YCC[2][0] * rIn + M_RGB2YCC[2][1] * gIn + M_RGB2YCC[2][2] * bIn;
          const zty = yOut, ztcb = compressCb(cbOut), ztcr = compressCr(crOut);
          let zy = zty, zcb = ztcb, zcr = ztcr;
          for (let it = 0; it < 12; it++) {
            const d = sampleGridTrilinear(stGrid, zy, zcb * COMP_S0, zcr * COMP_S1);
            zy = zty - d[0] / 256.0;
            zcb = ztcb - d[1] / 256.0;
            zcr = ztcr - d[2] / 256.0;
          }
          const ecb = expandCb(zcb), ecr = expandCr(zcr);
          const rc = clamp(M_YCC2RGB[0][0] * zy + M_YCC2RGB[0][1] * ecb + M_YCC2RGB[0][2] * ecr, 0.0, 1.0);
          const gc = clamp(M_YCC2RGB[1][0] * zy + M_YCC2RGB[1][1] * ecb + M_YCC2RGB[1][2] * ecr, 0.0, 1.0);
          const bc = clamp(M_YCC2RGB[2][0] * zy + M_YCC2RGB[2][1] * ecb + M_YCC2RGB[2][2] * ecr, 0.0, 1.0);

          // 2. Invert ST 8-term chroma (exact 4-quadrant analytic + 4 polish iters)
          const lum = CHROMA_OUT_INV[0][0] * rc + CHROMA_OUT_INV[0][1] * gc + CHROMA_OUT_INV[0][2] * bc;
          const cro = CHROMA_OUT_INV[1][0] * rc + CHROMA_OUT_INV[1][1] * gc + CHROMA_OUT_INV[1][2] * bc;
          const cbo = CHROMA_OUT_INV[2][0] * rc + CHROMA_OUT_INV[2][1] * gc + CHROMA_OUT_INV[2][2] * bc;
          const crp = cro / (cro < 0.0 ? g2 : g0);
          const cbp = cbo / (cbo < 0.0 ? g1 : g3);
          let bx = rc, by = gc, bz = bc, bestErr = Infinity, bestQMatch = -1;
          for (let a = 0; a < 2; a++) {
            const sr = srArr[a];
            for (let b = 0; b < 2; b++) {
              const sb = sbArr[b];
              let det = 1.0 - sr * sb;
              if (Math.abs(det) < 1e-6) det = det >= 0 ? 1e-6 : -1e-6;
              const rg = (crp - sb * cbp) / det;
              const bg = (cbp - sr * crp) / det;
              const gv = lum - w0 * rg - w2 * bg;
              const cx = clamp(gv + rg, 0.0, 1.0);
              const cy = clamp(gv, 0.0, 1.0);
              const cz = clamp(gv + bg, 0.0, 1.0);
              const cRg = cx - cy, cBg = cz - cy;
              const qMatch = ((a === 0 ? cRg >= 0.0 : cRg < 0.0) ? 1 : 0) +
                             ((b === 0 ? cBg >= 0.0 : cBg < 0.0) ? 1 : 0);
              const pr = applyChromaPixel(cx, cy, cz, stCoef);
              const err = (pr[0] - rc) * (pr[0] - rc) + (pr[1] - gc) * (pr[1] - gc) + (pr[2] - bc) * (pr[2] - bc);
              if (err + 1e-12 < bestErr || (Math.abs(err - bestErr) <= 1e-12 && qMatch > bestQMatch)) {
                bestErr = err; bestQMatch = qMatch; bx = cx; by = cy; bz = cz;
              }
            }
          }
          if (bestErr > 1e-10) {
            let sx = bx, sy = by, sz = bz;
            for (let it = 0; it < 4; it++) {
              const pr = applyChromaPixel(sx, sy, sz, stCoef);
              sx = clamp(sx + 0.55 * (rc - pr[0]), 0.0, 1.0);
              sy = clamp(sy + 0.55 * (gc - pr[1]), 0.0, 1.0);
              sz = clamp(sz + 0.55 * (bc - pr[2]), 0.0, 1.0);
            }
            const pr = applyChromaPixel(sx, sy, sz, stCoef);
            const err = (pr[0] - rc) * (pr[0] - rc) + (pr[1] - gc) * (pr[1] - gc) + (pr[2] - bc) * (pr[2] - bc);
            if (err < bestErr) { bx = sx; by = sy; bz = sz; }
          }

          // 3. Invert STOCK_GAMMA & ST_SEED_MATRIX
          const lr = invertStockGamma(bx);
          const lg = invertStockGamma(by);
          const lb = invertStockGamma(bz);
          out[idx]     = invStMat[0][0] * lr + invStMat[0][1] * lg + invStMat[0][2] * lb;
          out[idx + 1] = invStMat[1][0] * lr + invStMat[1][1] * lg + invStMat[1][2] * lb;
          out[idx + 2] = invStMat[2][0] * lr + invStMat[2][1] * lg + invStMat[2][2] * lb;
          idx += 3;
        }
      }
    }
    CACHED_BASE_LINEAR_33 = out;
    return out;
  }

  // --- Compute effective hardware stage parameters matching module_fl4.c::publish + stub_fl4.c ---
  function computeEffectiveParams(recipe, opts) {
    const s10 = clamp((opts.strength10 ?? recipe.defaults.strength10 ?? 10) | 0, 1, 10);
    const con = clamp((opts.contrast ?? recipe.defaults.contrast ?? 0) | 0, -9, 9);
    const hlt = clamp((opts.highlights ?? recipe.defaults.highlights ?? 0) | 0, -9, 9);
    const shd = clamp((opts.shadows ?? recipe.defaults.shadows ?? 0) | 0, -9, 9);
    const fade = clamp((opts.fade ?? recipe.defaults.fade ?? 0) | 0, 0, 9);
    const sat = clamp((opts.saturation ?? recipe.defaults.saturation ?? 0) | 0, -9, 9);
    const w1 = (opts.w1_q10 ?? 1348) | 0;
    const w2 = (opts.w2_q10 ?? 0) | 0;

    const blend = (s10 * 52429 + 256) >> 9;
    const eye = [1024, 0, 0, 0, 1024, 0, 0, 0, 1024];
    const matBlend = new Int32Array(9);
    for (let i = 0; i < 9; i++) {
      matBlend[i] = s10 < 10 ? (eye[i] + (((recipe.matrix[i] - eye[i]) * blend + 512) >> 10)) : recipe.matrix[i];
    }
    const matEff = new Int32Array(9);
    if (sat !== 0) {
      const weights = [306, 601, 117];
      const gainM = 1024 + sat * 64;
      for (let row = 0; row < 3; row++) {
        for (let col = 0; col < 3; col++) {
          let acc = 0;
          for (let k = 0; k < 3; k++) {
            let mix = ((1024 - gainM) * weights[k]) >> 10;
            if (row === k) mix += gainM;
            acc += mix * matBlend[k * 3 + col];
          }
          matEff[row * 3 + col] = (acc + 512) >> 10;
        }
      }
    } else {
      matEff.set(matBlend);
    }

    // Gamma: blend with STOCK_GAMMA -> zvc_tone_ordinate (contrast/highlights/shadows/fade) -> resample sub1
    const low = con - shd;
    const high = con + hlt;
    const floor = fade * 18;
    const gammaSub0 = new Int32Array(96);
    let prev = 0;
    for (let i = 0; i < 96; i++) {
      const base = D.STOCK_GAMMA[i];
      const tgt = recipe.gamma96[i];
      const x = s10 < 10 ? (base + (((tgt - base) * blend + 512) >> 10)) : tgt;
      let y = (low || high || floor) ? zvcToneOrdinate(x, low, high, floor) : clamp(x, 0, 1023);
      if (y < prev) y = prev;
      gammaSub0[i] = y;
      prev = y;
    }
    const gammaSub1 = resampleGammaG0S1(gammaSub0);

    // Effective coef8 from coef24 (or v1 coef) + strength blend + saturation gain
    const coefFull = new Int32Array(8);
    if (recipe.coef24 && recipe.coef24.length === 24) {
      for (let i = 0; i < 8; i++) {
        const p0 = recipe.coef24[i] + REFERENCE_T[i];
        const delta = (recipe.coef24[8 + i] * w1 + recipe.coef24[16 + i] * w2) >> 10;
        coefFull[i] = clamp(p0 + delta, i < 4 ? -256 : 0, 255);
      }
    } else {
      for (let i = 0; i < 8; i++) coefFull[i] = recipe.coef[i];
    }
    const coefEff = new Int32Array(8);
    if (s10 < 10 || sat !== 0) {
      const gainC = 1024 + sat * 48;
      for (let i = 0; i < 8; i++) {
        const cBase = i < 4 ? 0 : 128;
        let v = cBase + (((coefFull[i] - cBase) * blend + 512) >> 10);
        if (sat !== 0 && i >= 4) v = (v * gainC + 512) >> 10;
        coefEff[i] = clamp(v, i < 4 ? -256 : 0, 255);
      }
    } else {
      coefEff.set(coefFull);
    }

    // Scaled 5x9x9 grid
    let gridFlat = null;
    if (recipe.grid_enabled && recipe.grid_1620 && recipe.grid_1620.length === 405) {
      if (!recipe._decodedGridFlat) recipe._decodedGridFlat = decodeGridU32ToFlat(recipe.grid_1620);
      if (s10 < 10) {
        const src = recipe._decodedGridFlat;
        gridFlat = new Int8Array(405 * 3);
        for (let i = 0; i < 405 * 3; i++) {
          const v = src[i];
          const sc = (Math.abs(v) * blend + 512) >> 10;
          gridFlat[i] = clamp(v < 0 ? -sc : sc, -64, 63);
        }
      } else {
        gridFlat = recipe._decodedGridFlat;
      }
    }

    return { matEff, coefEff, gammaSub0, gammaSub1, gridFlat };
  }

  // Bake a 33^3 Float32 LUT (B outer, G middle, R inner) for fast 60fps Canvas rendering
  function bakeRecipeCube33(recipe, opts = {}) {
    if (recipe.kind === 'cube') {
      return bakeExternalCube33(recipe, opts);
    }
    const base33 = getBaseLinear33();
    const { matEff, coefEff, gammaSub0, gammaSub1, gridFlat } = computeEffectiveParams(recipe, opts);
    const m00 = matEff[0] / 1024.0, m01 = matEff[1] / 1024.0, m02 = matEff[2] / 1024.0;
    const m10 = matEff[3] / 1024.0, m11 = matEff[4] / 1024.0, m12 = matEff[5] / 1024.0;
    const m20 = matEff[6] / 1024.0, m21 = matEff[7] / 1024.0, m22 = matEff[8] / 1024.0;

    const total = 33 * 33 * 33;
    const lut33 = new Float32Array(total * 3);
    for (let i = 0; i < total; i++) {
      const p = i * 3;
      const br = base33[p], bg = base33[p + 1], bb = base33[p + 2];
      const lr = m00 * br + m01 * bg + m02 * bb;
      const lg = m10 * br + m11 * bg + m12 * bb;
      const lb = m20 * br + m21 * bg + m22 * bb;
      const gr = applyGammaScalar(lr, gammaSub1, SUB1_AXIS);
      const gg = applyGammaScalar(lg, gammaSub1, SUB1_AXIS);
      const gb = applyGammaScalar(lb, gammaSub1, SUB1_AXIS);
      const ch = applyChromaPixel(gr, gg, gb, coefEff);
      const out = gridFlat ? applyGridPixel(ch[0], ch[1], ch[2], gridFlat) : ch;
      lut33[p] = out[0];
      lut33[p + 1] = out[1];
      lut33[p + 2] = out[2];
    }
    return { size: 33, data: lut33, gammaSub0, gammaSub1, matEff, coefEff };
  }

  function normalizeCubeCoord(v, dmin, dmax, idx) {
    const lo = dmin ? dmin[idx] : 0.0;
    const hi = dmax ? dmax[idx] : 1.0;
    return (clamp(v, lo, hi) - lo) / (hi - lo);
  }

  function sampleCubeTable(table, size, r, g, b, domainMin = null, domainMax = null) {
    const s1 = size - 1;
    const x = normalizeCubeCoord(r, domainMin, domainMax, 0) * s1;
    const y = normalizeCubeCoord(g, domainMin, domainMax, 1) * s1;
    const z = normalizeCubeCoord(b, domainMin, domainMax, 2) * s1;
    const x0 = x >= s1 ? s1 - 1 : Math.floor(x);
    const y0 = y >= s1 ? s1 - 1 : Math.floor(y);
    const z0 = z >= s1 ? s1 - 1 : Math.floor(z);
    const dx = x - x0, dy = y - y0, dz = z - z0;
    const rx = 1 - dx, ry = 1 - dy, rz = 1 - dz;
    const strideY = size * 3;
    const strideZ = size * size * 3;
    const c000 = z0 * strideZ + y0 * strideY + x0 * 3;
    const c100 = c000 + 3;
    const c010 = c000 + strideY;
    const c110 = c010 + 3;
    const c001 = c000 + strideZ;
    const c101 = c001 + 3;
    const c011 = c001 + strideY;
    const c111 = c011 + 3;
    const w000 = rx * ry * rz, w100 = dx * ry * rz;
    const w010 = rx * dy * rz, w110 = dx * dy * rz;
    const w001 = rx * ry * dz, w101 = dx * ry * dz;
    const w011 = rx * dy * dz, w111 = dx * dy * dz;
    return [
      table[c000] * w000 + table[c100] * w100 + table[c010] * w010 + table[c110] * w110 +
      table[c001] * w001 + table[c101] * w101 + table[c011] * w011 + table[c111] * w111,
      table[c000 + 1] * w000 + table[c100 + 1] * w100 + table[c010 + 1] * w010 + table[c110 + 1] * w110 +
      table[c001 + 1] * w001 + table[c101 + 1] * w101 + table[c011 + 1] * w011 + table[c111 + 1] * w111,
      table[c000 + 2] * w000 + table[c100 + 2] * w100 + table[c010 + 2] * w010 + table[c110 + 2] * w110 +
      table[c001 + 2] * w001 + table[c101 + 2] * w101 + table[c011 + 2] * w011 + table[c111 + 2] * w111,
    ];
  }

  function sampleCubeTableTetrahedral(table, size, r, g, b, domainMin = null, domainMax = null) {
    const s1 = size - 1;
    const x = normalizeCubeCoord(r, domainMin, domainMax, 0) * s1;
    const y = normalizeCubeCoord(g, domainMin, domainMax, 1) * s1;
    const z = normalizeCubeCoord(b, domainMin, domainMax, 2) * s1;
    const x0 = x >= s1 ? s1 - 1 : Math.floor(x);
    const y0 = y >= s1 ? s1 - 1 : Math.floor(y);
    const z0 = z >= s1 ? s1 - 1 : Math.floor(z);
    const fx = x - x0, fy = y - y0, fz = z - z0;
    const sx = 3, sy = size * 3, sz = size * size * 3;
    const c000 = z0 * sz + y0 * sy + x0 * sx;
    const c111 = c000 + sx + sy + sz;
    let c1, c2, w0, w1, w2, w3;
    if (fx >= fy) {
      if (fy >= fz) {
        c1 = c000 + sx; c2 = c1 + sy;
        w0 = 1 - fx; w1 = fx - fy; w2 = fy - fz; w3 = fz;
      } else if (fx >= fz) {
        c1 = c000 + sx; c2 = c1 + sz;
        w0 = 1 - fx; w1 = fx - fz; w2 = fz - fy; w3 = fy;
      } else {
        c1 = c000 + sz; c2 = c1 + sx;
        w0 = 1 - fz; w1 = fz - fx; w2 = fx - fy; w3 = fy;
      }
    } else {
      if (fz >= fy) {
        c1 = c000 + sz; c2 = c1 + sy;
        w0 = 1 - fz; w1 = fz - fy; w2 = fy - fx; w3 = fx;
      } else if (fz >= fx) {
        c1 = c000 + sy; c2 = c1 + sz;
        w0 = 1 - fy; w1 = fy - fz; w2 = fz - fx; w3 = fx;
      } else {
        c1 = c000 + sy; c2 = c1 + sx;
        w0 = 1 - fy; w1 = fy - fx; w2 = fx - fz; w3 = fz;
      }
    }
    return [
      table[c000] * w0 + table[c1] * w1 + table[c2] * w2 + table[c111] * w3,
      table[c000 + 1] * w0 + table[c1 + 1] * w1 + table[c2 + 1] * w2 + table[c111 + 1] * w3,
      table[c000 + 2] * w0 + table[c1 + 2] * w1 + table[c2 + 2] * w2 + table[c111 + 2] * w3,
    ];
  }

  // Exact D65 linear sRGB (BT.709) -> target camera gamut matrices (verified via colour-science)
  const M_SRGB_TO_FGAMUT = [
    [0.62744137, 0.32929746, 0.04335146],
    [0.06902762, 0.91958067, 0.01136142],
    [0.01636424, 0.08801716, 0.89556497],
  ];
  const M_SRGB_TO_FGAMUT_C = [
    [0.51708728, 0.41295276, 0.07002597],
    [0.08855655, 0.80929859, 0.10211757],
    [0.01772174, 0.10945241, 0.87277282],
  ];
  const M_ISP_TO_SCENE709 = [
    [8.1300503705, -2.5260090984, -0.8857121157],
    [-0.9446621997, 8.0916420092, -2.4286506532],
    [-0.0504278203, -2.2850303410, 7.0537873176],
  ];
  const M_SRGB_TO_SGAMUT3_CINE = [
    [0.645679, 0.259115, 0.095206],
    [0.087530, 0.759700, 0.152770],
    [0.036957, 0.129281, 0.833762],
  ];
  const M_SRGB_TO_VGAMUT = [
    [0.58522875, 0.32265616, 0.09219610],
    [0.07852592, 0.81966271, 0.10178176],
    [0.02276609, 0.11422173, 0.86295943],
  ];
  const M_SRGB_TO_P3 = [
    [0.82246197, 0.17753803, 0.0],
    [0.03319420, 0.96680580, 0.0],
    [0.01708263, 0.07239744, 0.91051993],
  ];
  const M_P3_TO_SRGB = invert3x3(M_SRGB_TO_P3);

  function srgbToLin(v) {
    return v <= 0.04045 ? v / 12.92 : Math.pow((v + 0.055) / 1.055, 2.4);
  }
  function linToSrgb(v) {
    const x = clamp(v, 0.0, 1.0);
    return x <= 0.0031308 ? x * 12.92 : 1.055 * Math.pow(x, 1.0 / 2.4) - 0.055;
  }
  function applyOutTransfer(rgb, outTransfer) {
    const r0 = clamp(rgb[0], 0.0, 1.0);
    const g0 = clamp(rgb[1], 0.0, 1.0);
    const b0 = clamp(rgb[2], 0.0, 1.0);
    if (outTransfer === 'gamma22') {
      return [
        linToSrgb(Math.pow(r0, 2.2)),
        linToSrgb(Math.pow(g0, 2.2)),
        linToSrgb(Math.pow(b0, 2.2)),
      ];
    }
    return [r0, g0, b0];
  }
  function encFLog(x) {
    return x >= 0.00089 ? (0.344676 * Math.log10(0.555556 * x + 0.009468) + 0.790453) : (8.735631 * x + 0.092864);
  }
  function encFLog2(x) {
    return x >= 0.000889 ? (0.245281 * Math.log10(5.555556 * x + 0.064829) + 0.384316) : (8.799461 * x + 0.092864);
  }
  function encSLog3(x) {
    return x >= 0.01125 ? ((420.0 + Math.log10((x + 0.01) / 0.19) * 261.5) / 1023.0) : ((x * (171.2102946929 - 95.0) / 0.01125 + 95.0) / 1023.0);
  }
  function encVLog(x) {
    return x >= 0.01 ? (0.241514 * Math.log10(x + 0.00873) + 0.598206) : (5.6 * x + 0.125);
  }

  function evalExternalCubePixel(cubeLook, r, g, b, cubeSpace, evShift, cubeOutTransfer = 'srgb', ispBase = null) {
    const dmin = cubeLook.domainMin || [0.0, 0.0, 0.0];
    const dmax = cubeLook.domainMax || [1.0, 1.0, 1.0];
    if (cubeSpace === 'srgb' && Math.abs(evShift) < 1e-6) {
      return applyOutTransfer(
        sampleCubeTableTetrahedral(cubeLook.cubeData, cubeLook.cubeSize, r, g, b, dmin, dmax),
        cubeOutTransfer
      );
    }
    const gain = Math.pow(2.0, evShift || 0.0);
    let lr, lg, lb;
    if (ispBase && (cubeSpace === 'flog-zve10' || cubeSpace === 'flog2-zve10' || cubeSpace === 'flog2c-zve10')) {
      const br = ispBase[0], bg = ispBase[1], bb = ispBase[2];
      lr = Math.max(0.0, (M_ISP_TO_SCENE709[0][0] * br + M_ISP_TO_SCENE709[0][1] * bg + M_ISP_TO_SCENE709[0][2] * bb) * gain);
      lg = Math.max(0.0, (M_ISP_TO_SCENE709[1][0] * br + M_ISP_TO_SCENE709[1][1] * bg + M_ISP_TO_SCENE709[1][2] * bb) * gain);
      lb = Math.max(0.0, (M_ISP_TO_SCENE709[2][0] * br + M_ISP_TO_SCENE709[2][1] * bg + M_ISP_TO_SCENE709[2][2] * bb) * gain);
    } else {
      lr = srgbToLin(r) * gain;
      lg = srgbToLin(g) * gain;
      lb = srgbToLin(b) * gain;
    }
    if (cubeSpace === 'srgb') {
      return applyOutTransfer(
        sampleCubeTableTetrahedral(cubeLook.cubeData, cubeLook.cubeSize, linToSrgb(lr), linToSrgb(lg), linToSrgb(lb), dmin, dmax),
        cubeOutTransfer
      );
    }
    if (cubeSpace === 'display-p3') {
      const pr = clamp(M_SRGB_TO_P3[0][0] * lr + M_SRGB_TO_P3[0][1] * lg + M_SRGB_TO_P3[0][2] * lb, 0, 1);
      const pg = clamp(M_SRGB_TO_P3[1][0] * lr + M_SRGB_TO_P3[1][1] * lg + M_SRGB_TO_P3[1][2] * lb, 0, 1);
      const pb = clamp(M_SRGB_TO_P3[2][0] * lr + M_SRGB_TO_P3[2][1] * lg + M_SRGB_TO_P3[2][2] * lb, 0, 1);
      const oP3 = sampleCubeTableTetrahedral(cubeLook.cubeData, cubeLook.cubeSize, linToSrgb(pr), linToSrgb(pg), linToSrgb(pb), dmin, dmax);
      const olr = srgbToLin(clamp(oP3[0], 0, 1)), olg = srgbToLin(clamp(oP3[1], 0, 1)), olb = srgbToLin(clamp(oP3[2], 0, 1));
      const linR = M_P3_TO_SRGB[0][0] * olr + M_P3_TO_SRGB[0][1] * olg + M_P3_TO_SRGB[0][2] * olb;
      const linG = M_P3_TO_SRGB[1][0] * olr + M_P3_TO_SRGB[1][1] * olg + M_P3_TO_SRGB[1][2] * olb;
      const linB = M_P3_TO_SRGB[2][0] * olr + M_P3_TO_SRGB[2][1] * olg + M_P3_TO_SRGB[2][2] * olb;
      const gray = clamp(0.2126 * linR + 0.7152 * linG + 0.0722 * linB, 0.0, 1.0);
      const chR = linR - gray, chG = linG - gray, chB = linB - gray;
      let scale = 1.0;
      for (const ch of [chR, chG, chB]) {
        if (ch > 0.0) scale = Math.min(scale, (1.0 - gray) / ch);
        else if (ch < 0.0) scale = Math.min(scale, -gray / ch);
      }
      return [
        linToSrgb(gray + chR * scale),
        linToSrgb(gray + chG * scale),
        linToSrgb(gray + chB * scale),
      ];
    }
    let M = M_SRGB_TO_FGAMUT, enc = encFLog;
    if (cubeSpace === 'flog2' || cubeSpace === 'flog2-zve10') { M = M_SRGB_TO_FGAMUT; enc = encFLog2; }
    else if (cubeSpace === 'flog2c' || cubeSpace === 'flog2c-zve10') { M = M_SRGB_TO_FGAMUT_C; enc = encFLog2; }
    else if (cubeSpace === 'slog3') { M = M_SRGB_TO_SGAMUT3_CINE; enc = encSLog3; }
    else if (cubeSpace === 'vlog') { M = M_SRGB_TO_VGAMUT; enc = encVLog; }
    const cr = Math.max(0.0, M[0][0] * lr + M[0][1] * lg + M[0][2] * lb);
    const cg = Math.max(0.0, M[1][0] * lr + M[1][1] * lg + M[1][2] * lb);
    const cb = Math.max(0.0, M[2][0] * lr + M[2][1] * lg + M[2][2] * lb);
    const rawOut = sampleCubeTableTetrahedral(
      cubeLook.cubeData, cubeLook.cubeSize,
      enc(cr), enc(cg), enc(cb), dmin, dmax
    );
    return applyOutTransfer(rawOut, cubeOutTransfer);
  }

  function autoAlignCubeEv(cubeLook, cubeSpace, cubeOutTransfer = 'srgb') {
    if (!cubeLook || cubeLook.kind !== 'cube' || cubeSpace === 'srgb' || cubeSpace === 'display-p3') return 0.0;
    const isPhys = cubeSpace === 'flog-zve10' || cubeSpace === 'flog2-zve10' || cubeSpace === 'flog2c-zve10';
    const targetLuma = 0.461;
    const midSrgb = 0.461356;
    const midIsp = isPhys ? [0.038149, 0.038149, 0.038149] : null;
    let lo = -3.0, hi = 3.0;
    for (let it = 0; it < 18; it++) {
      const mid = 0.5 * (lo + hi);
      const o = evalExternalCubePixel(cubeLook, midSrgb, midSrgb, midSrgb, cubeSpace, mid, cubeOutTransfer, midIsp);
      const lum = 0.2126 * o[0] + 0.7152 * o[1] + 0.0722 * o[2];
      if (lum < targetLuma) lo = mid;
      else hi = mid;
    }
    return Math.round(0.5 * (lo + hi) * 10) / 10;
  }

  function bakeExternalCube33(cubeLook, opts = {}) {
    const s10 = clamp((opts.strength10 ?? 10) | 0, 1, 10);
    const alpha = s10 / 10.0;
    const cubeSpace = opts.cubeSpace || 'srgb';
    const cubeOutTransfer = opts.cubeOutTransfer || 'srgb';
    const evShift = Number(opts.evShift ?? 0.0);
    const useIsp = cubeSpace === 'flog-zve10' || cubeSpace === 'flog2-zve10' || cubeSpace === 'flog2c-zve10';
    const base33 = useIsp ? getBaseLinear33() : null;
    const N = 33;
    const lut33 = new Float32Array(N * N * N * 3);
    let idx = 0;
    for (let bi = 0; bi < N; bi++) {
      const b = bi / 32.0;
      for (let gi = 0; gi < N; gi++) {
        const g = gi / 32.0;
        for (let ri = 0; ri < N; ri++) {
          const r = ri / 32.0;
          const ispPt = base33 ? [base33[idx], base33[idx + 1], base33[idx + 2]] : null;
          const o = evalExternalCubePixel(cubeLook, r, g, b, cubeSpace, evShift, cubeOutTransfer, ispPt);
          lut33[idx]     = r + (o[0] - r) * alpha;
          lut33[idx + 1] = g + (o[1] - g) * alpha;
          lut33[idx + 2] = b + (o[2] - b) * alpha;
          idx += 3;
        }
      }
    }
    return { size: 33, data: lut33, gammaSub0: null, gammaSub1: null };
  }

  // Apply 33^3 Float32 LUT to RGBA ImageData (fast inlined trilinear)
  function applyLut33ToImageData(srcPixels, dstPixels, lut33) {
    const scale = 32.0 / 255.0;
    const len = srcPixels.length;
    for (let i = 0; i < len; i += 4) {
      const x = srcPixels[i] * scale;
      const y = srcPixels[i + 1] * scale;
      const z = srcPixels[i + 2] * scale;
      const x0 = x >= 32.0 ? 31 : (x | 0);
      const y0 = y >= 32.0 ? 31 : (y | 0);
      const z0 = z >= 32.0 ? 31 : (z | 0);
      const dx = x - x0, dy = y - y0, dz = z - z0;
      const rx = 1.0 - dx, ry = 1.0 - dy, rz = 1.0 - dz;
      const c000 = (z0 * 1089 + y0 * 33 + x0) * 3;
      const c100 = c000 + 3;
      const c010 = c000 + 99;
      const c110 = c010 + 3;
      const c001 = c000 + 3267;
      const c101 = c001 + 3;
      const c011 = c001 + 99;
      const c111 = c011 + 3;
      const w000 = rx * ry * rz, w100 = dx * ry * rz;
      const w010 = rx * dy * rz, w110 = dx * dy * rz;
      const w001 = rx * ry * dz, w101 = dx * ry * dz;
      const w011 = rx * dy * dz, w111 = dx * dy * dz;

      const or = lut33[c000] * w000 + lut33[c100] * w100 + lut33[c010] * w010 + lut33[c110] * w110 +
                 lut33[c001] * w001 + lut33[c101] * w101 + lut33[c011] * w011 + lut33[c111] * w111;
      const og = lut33[c000 + 1] * w000 + lut33[c100 + 1] * w100 + lut33[c010 + 1] * w010 + lut33[c110 + 1] * w110 +
                 lut33[c001 + 1] * w001 + lut33[c101 + 1] * w101 + lut33[c011 + 1] * w011 + lut33[c111 + 1] * w111;
      const ob = lut33[c000 + 2] * w000 + lut33[c100 + 2] * w100 + lut33[c010 + 2] * w010 + lut33[c110 + 2] * w110 +
                 lut33[c001 + 2] * w001 + lut33[c101 + 2] * w101 + lut33[c011 + 2] * w011 + lut33[c111 + 2] * w111;

      dstPixels[i]     = or <= 0 ? 0 : or >= 1 ? 255 : (or * 255.0 + 0.5) | 0;
      dstPixels[i + 1] = og <= 0 ? 0 : og >= 1 ? 255 : (og * 255.0 + 0.5) | 0;
      dstPixels[i + 2] = ob <= 0 ? 0 : ob >= 1 ? 255 : (ob * 255.0 + 0.5) | 0;
      dstPixels[i + 3] = srcPixels[i + 3];
    }
  }

  // --- ZVLOOK01 v2 binary parser & packer ---
  const textDecoder = new TextDecoder('utf-8');
  const textEncoder = new TextEncoder();

  function readCString(bytes, offset, maxLen) {
    let end = offset;
    while (end < offset + maxLen && bytes[end] !== 0) end++;
    return textDecoder.decode(bytes.subarray(offset, end));
  }

  function unpackBundle(arrayBuffer) {
    const bytes = new Uint8Array(arrayBuffer);
    const dv = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
    if (bytes.length < 24) throw new Error('Bundle too short');
    const magic = textDecoder.decode(bytes.subarray(0, 8));
    if (magic !== 'ZVLOOK01') throw new Error(`Invalid bundle magic: ${magic}`);
    const version = dv.getUint32(8, true);
    const count = dv.getUint32(12, true);
    const stride = dv.getUint32(16, true);
    const expectedStride = version === 2 ? BUNDLE_ENTRY_V2 : (version === 1 ? BUNDLE_ENTRY_V1 : -1);
    if (stride !== expectedStride || count < 1 || count > MAX_PACK_SLOTS) {
      throw new Error(`Invalid bundle header (v${version}, count=${count}, stride=${stride})`);
    }
    if (bytes.length !== 24 + count * stride) {
      throw new Error(`Bundle length mismatch (${bytes.length} != ${24 + count * stride})`);
    }
    const storedCrc = dv.getUint32(bytes.length - 4, true);
    if (crc32(bytes, 0, bytes.length - 4) !== storedCrc) {
      throw new Error('Outer bundle CRC32 check failed');
    }

    const looks = [];
    for (let i = 0; i < count; i++) {
      const base = 20 + i * stride;
      const entryBytes = bytes.slice(base, base + stride);
      const edv = new DataView(entryBytes.buffer);
      const entryCrc = edv.getUint32(stride - 4, true);
      if (crc32(entryBytes, 0, stride - 4) !== entryCrc) {
        throw new Error(`Inner entry CRC32 check failed at slot ${i + 1}`);
      }
      const id = readCString(entryBytes, 0, 32);
      const name = readCString(entryBytes, 32, 64);
      const revision = edv.getUint32(96, true);
      const flags = edv.getUint32(100, true);
      const defaults = {
        contrast: edv.getInt8(104),
        highlights: edv.getInt8(105),
        shadows: edv.getInt8(106),
        saturation: edv.getInt8(107),
        fade: edv.getUint8(108),
        strength10: edv.getUint8(109),
      };
      const matrix = [];
      for (let k = 0; k < 9; k++) matrix.push(edv.getInt16(112 + k * 2, true));
      const coef = [];
      for (let k = 0; k < 8; k++) coef.push(edv.getInt16(132 + k * 2, true));
      const gamma96 = [];
      for (let k = 0; k < 96; k++) gamma96.push(edv.getUint32(148 + k * 4, true));
      const grid_enabled = Boolean(flags & 1);
      const grid_1620 = [];
      if (grid_enabled) {
        for (let k = 0; k < 405; k++) grid_1620.push(edv.getUint32(532 + k * 4, true));
      }
      const look = {
        kind: 'zvelook',
        schema: version === 2 ? 'zve10-look/2' : 'zve10-look/1',
        id, name, revision, flags, defaults, matrix, gamma96, grid_enabled, grid_1620,
        _rawEntryV2: version === 2 ? entryBytes : null,
        _entryCrcHex: entryCrc.toString(16).padStart(8, '0'),
      };
      if (version === 2) {
        const coef24 = [];
        for (let k = 0; k < 24; k++) coef24.push(edv.getInt16(2152 + k * 2, true));
        look.coef24 = coef24;
      } else {
        look.coef = coef;
        // Auto-upgrade in memory to static coef24 for packing
        look.coef24 = coef.map((v, idx) => v - REFERENCE_T[idx]).concat(new Array(16).fill(0));
      }
      looks.push(look);
    }
    return { version, count, looks };
  }

  function packRecipeEntryV2(look) {
    if (look._rawEntryV2 && look._rawEntryV2.length === BUNDLE_ENTRY_V2) {
      return look._rawEntryV2;
    }
    const buf = new Uint8Array(BUNDLE_ENTRY_V2);
    const dv = new DataView(buf.buffer);
    const idB = textEncoder.encode(String(look.id || 'custom-look')).slice(0, 31);
    const nameB = textEncoder.encode(String(look.name || 'Custom Look')).slice(0, 63);
    buf.set(idB, 0);
    buf.set(nameB, 32);
    dv.setUint32(96, (look.revision || 1) >>> 0, true);
    const flags = (look.grid_enabled ? 1 : 0) | 2;
    dv.setUint32(100, flags >>> 0, true);
    const d = look.defaults || {};
    dv.setInt8(104, clamp((d.contrast ?? 0) | 0, -9, 9));
    dv.setInt8(105, clamp((d.highlights ?? 0) | 0, -9, 9));
    dv.setInt8(106, clamp((d.shadows ?? 0) | 0, -9, 9));
    dv.setInt8(107, clamp((d.saturation ?? 0) | 0, -9, 9));
    dv.setUint8(108, clamp((d.fade ?? 0) | 0, 0, 9));
    dv.setUint8(109, clamp((d.strength10 ?? 10) | 0, 1, 10));
    for (let i = 0; i < 9; i++) dv.setInt16(112 + i * 2, look.matrix[i], true);
    for (let i = 0; i < 96; i++) dv.setUint32(148 + i * 4, look.gamma96[i] >>> 0, true);
    if (look.grid_enabled && look.grid_1620 && look.grid_1620.length === 405) {
      for (let i = 0; i < 405; i++) dv.setUint32(532 + i * 4, look.grid_1620[i] >>> 0, true);
    }
    const c24 = look.coef24 || look.coef.map((v, idx) => v - REFERENCE_T[idx]).concat(new Array(16).fill(0));
    for (let i = 0; i < 24; i++) dv.setInt16(2152 + i * 2, c24[i], true);
    const innerCrc = crc32(buf, 0, BUNDLE_ENTRY_V2 - 4);
    dv.setUint32(BUNDLE_ENTRY_V2 - 4, innerCrc, true);
    return buf;
  }

  function packBundleV2(looks) {
    if (!looks.length || looks.length > MAX_PACK_SLOTS) {
      throw new Error(`Bundle requires 1..${MAX_PACK_SLOTS} looks`);
    }
    const seen = new Set();
    const entries = [];
    for (const look of looks) {
      if (look.kind === 'cube') throw new Error(`Cannot pack raw .cube "${look.name}" directly into camera .bin`);
      if (seen.has(look.id)) throw new Error(`Duplicate look ID "${look.id}"`);
      seen.add(look.id);
      entries.push(packRecipeEntryV2(look));
    }
    const total = 24 + entries.length * BUNDLE_ENTRY_V2;
    const out = new Uint8Array(total);
    const dv = new DataView(out.buffer);
    out.set(textEncoder.encode('ZVLOOK01'), 0);
    dv.setUint32(8, 2, true);
    dv.setUint32(12, entries.length, true);
    dv.setUint32(16, BUNDLE_ENTRY_V2, true);
    for (let i = 0; i < entries.length; i++) {
      out.set(entries[i], 20 + i * BUNDLE_ENTRY_V2);
    }
    dv.setUint32(total - 4, crc32(out, 0, total - 4), true);
    return out;
  }

  function parseZveLookJson(text) {
    const obj = JSON.parse(text);
    if (!obj || (obj.schema !== 'zve10-look/2' && obj.schema !== 'zve10-look/1')) {
      throw new Error('Unsupported .zvelook schema');
    }
    if (!Array.isArray(obj.matrix) || obj.matrix.length !== 9 || !Array.isArray(obj.gamma96) || obj.gamma96.length !== 96) {
      throw new Error('Invalid .zvelook matrix or gamma96');
    }
    const look = {
      kind: 'zvelook',
      schema: obj.schema,
      id: String(obj.id || 'custom-look').trim(),
      name: String(obj.name || obj.id || 'Custom Look').trim(),
      revision: obj.revision || 1,
      matrix: obj.matrix.slice(),
      gamma96: obj.gamma96.slice(),
      grid_enabled: Boolean(obj.grid_enabled),
      grid_1620: obj.grid_enabled ? obj.grid_1620.slice() : [],
      defaults: Object.assign({ contrast: 0, highlights: 0, shadows: 0, saturation: 0, fade: 0, strength10: 10 }, obj.defaults || {}),
      coef24: obj.coef24 ? obj.coef24.slice() : obj.coef.map((v, i) => v - REFERENCE_T[i]).concat(new Array(16).fill(0)),
      _rawEntryV2: null,
    };
    return look;
  }

  // --- Adobe .cube 3D LUT parser ---
  function parseCubeText(text, filename = 'custom.cube') {
    let size = 0;
    let title = filename.replace(/\.cube$/i, '');
    let dmin = [0, 0, 0], dmax = [1, 1, 1];
    const nums = [];
    const lines = text.split(/\r?\n/);
    for (let i = 0; i < lines.length; i++) {
      const line = lines[i].trim();
      if (!line || line.startsWith('#')) continue;
      if (line.startsWith('TITLE')) {
        const m = line.match(/TITLE\s+"([^"]+)"/i) || line.match(/TITLE\s+(.+)/i);
        if (m) title = m[1].trim();
        continue;
      }
      if (line.startsWith('LUT_3D_SIZE')) {
        size = parseInt(line.split(/\s+/)[1], 10);
        continue;
      }
      if (line.startsWith('DOMAIN_MIN')) {
        const p = line.split(/\s+/).slice(1).map(Number);
        if (p.length === 3) dmin = p;
        continue;
      }
      if (line.startsWith('DOMAIN_MAX')) {
        const p = line.split(/\s+/).slice(1).map(Number);
        if (p.length === 3) dmax = p;
        continue;
      }
      if (/^[A-Za-z_]/.test(line)) {
        const kw = line.split(/\s+/)[0].toUpperCase();
        if (kw === 'LUT_1D_SIZE' || kw === 'LUT_1D_INPUT_RANGE') {
          throw new Error(`Unsupported 1D/shaper .cube directive: ${kw}`);
        }
        continue;
      }
      const parts = line.split(/\s+/);
      if (parts.length >= 3) {
        const r = parseFloat(parts[0]), g = parseFloat(parts[1]), b = parseFloat(parts[2]);
        if (Number.isFinite(r) && Number.isFinite(g) && Number.isFinite(b)) {
          nums.push(r, g, b);
        }
      }
    }
    if (size < 2 || nums.length !== size * size * size * 3) {
      throw new Error(`Invalid .cube LUT (size=${size}, entries=${nums.length / 3})`);
    }
    for (let c = 0; c < 3; c++) {
      if (!Number.isFinite(dmin[c]) || !Number.isFinite(dmax[c]) || !(dmax[c] > dmin[c])) {
        throw new Error('DOMAIN_MAX must exceed DOMAIN_MIN');
      }
    }
    const headerText = lines.slice(0, 20).join('\n');
    const isFujiOfficial = /FUJIFILM/i.test(headerText) || /^flog2?c?_to_/i.test(filename);
    return {
      kind: 'cube',
      id: 'cube-' + filename.toLowerCase().replace(/[^a-z0-9]+/g, '-').slice(0, 24),
      name: `${title} (.cube)`,
      cubeSize: size,
      cubeData: new Float64Array(nums),
      domainMin: dmin,
      domainMax: dmax,
      isFujiOfficial,
      defaults: { contrast: 0, highlights: 0, shadows: 0, saturation: 0, fade: 0, strength10: 10 },
    };
  }

  // Find true outer EOI (0xFF 0xD9) of a JPEG stream starting at startOff by skipping marker
  // segments according to their declared 16-bit lengths (so embedded APP1/EXIF FF D9 never truncates!).
  function findJpegEndBySegments(u8, startOff, limit) {
    if (startOff + 4 > limit || u8[startOff] !== 0xff || u8[startOff + 1] !== 0xd8) return -1;
    let p = startOff + 2;
    let sawSof = false;
    while (p + 1 < limit) {
      if (u8[p] !== 0xff) return -1;
      while (p < limit && u8[p] === 0xff) p++;
      if (p >= limit) return -1;
      const m = u8[p++];
      if (m === 0xd9) return sawSof ? p : -1;
      if (m === 0x00 || m === 0x01 || (m >= 0xd0 && m <= 0xd8)) continue;
      if (p + 2 > limit) return -1;
      const segLen = (u8[p] << 8) | u8[p + 1];
      if (segLen < 2 || p + segLen > limit) return -1;
      if (m === 0xc0 || m === 0xc1 || m === 0xc2) sawSof = true;
      p += segLen;
      if (m === 0xda) {
        // Entropy-coded scan data: skip stuffed 0xFF 0x00, fill 0xFF 0xFF, and RST0..7 until next real marker
        while (p + 1 < limit) {
          if (u8[p] !== 0xff) { p++; continue; }
          while (p + 1 < limit && u8[p + 1] === 0xff) p++;
          if (p + 1 >= limit) return -1;
          const nextM = u8[p + 1];
          if (nextM === 0x00 || (nextM >= 0xd0 && nextM <= 0xd7)) {
            p += 2;
            continue;
          }
          if (nextM === 0xd9) return sawSof ? (p + 2) : -1;
          break; // Multi-scan SOS or DNL/COM/APP marker before EOI
        }
      }
    }
    return -1;
  }

  // --- Zero-dependency Sony .ARW / TIFF embedded full-size JPEG preview extractor ---
  function extractEmbeddedJpegFromRaw(arrayBuffer) {
    const u8 = new Uint8Array(arrayBuffer);
    const limit = Math.min(u8.length, 12 * 1024 * 1024);
    let bestStart = -1, bestEnd = -1;

    // 1. Check TIFF IFD0 / SubIFD JPEGInterchangeFormat (0x0201) + Length (0x0202) first when present
    if (limit >= 16 && ((u8[0] === 0x49 && u8[1] === 0x49 && u8[2] === 42 && u8[3] === 0) ||
                        (u8[0] === 0x4d && u8[1] === 0x4d && u8[2] === 0 && u8[3] === 42))) {
      const dv = new DataView(u8.buffer, u8.byteOffset, limit);
      const le = u8[0] === 0x49;
      const visited = new Set();
      const queue = [dv.getUint32(4, le)];
      while (queue.length > 0 && visited.size < 16) {
        const ifdOff = queue.shift();
        if (!ifdOff || visited.has(ifdOff) || ifdOff + 2 > limit) continue;
        visited.add(ifdOff);
        const count = dv.getUint16(ifdOff, le);
        let jpgOff = 0, jpgLen = 0;
        for (let e = 0; e < count; e++) {
          const eo = ifdOff + 2 + e * 12;
          if (eo + 12 > limit) break;
          const tag = dv.getUint16(eo, le);
          const type = dv.getUint16(eo + 2, le);
          const n = dv.getUint32(eo + 4, le);
          const val = dv.getUint32(eo + 8, le);
          if (tag === 0x0201) jpgOff = val;
          else if (tag === 0x0202) jpgLen = val;
          else if (tag === 0x014a && type === 4) {
            if (n === 1) queue.push(val);
            else if (n > 1 && n <= 8 && val + n * 4 <= limit) {
              for (let k = 0; k < n; k++) queue.push(dv.getUint32(val + k * 4, le));
            }
          }
        }
        const nextIfdOff = ifdOff + 2 + count * 12;
        if (nextIfdOff + 4 <= limit) queue.push(dv.getUint32(nextIfdOff, le));
        if (jpgOff > 0 && jpgLen > 1024 && jpgOff + jpgLen <= limit &&
            u8[jpgOff] === 0xff && u8[jpgOff + 1] === 0xd8) {
          const segEnd = findJpegEndBySegments(u8, jpgOff, Math.min(limit, jpgOff + jpgLen + 16));
          const end = segEnd > jpgOff ? segEnd : (jpgOff + jpgLen);
          if ((end - jpgOff) > (bestEnd - bestStart)) {
            bestStart = jpgOff;
            bestEnd = end;
          }
        }
      }
    }

    // 2. Segment-aware marker scan fallback across all valid JPEG SOI markers
    let i = 0;
    while (i + 3 < limit) {
      if (u8[i] === 0xff && u8[i + 1] === 0xd8 && u8[i + 2] === 0xff) {
        const end = findJpegEndBySegments(u8, i, limit);
        if (end > i + 128) {
          if ((end - i) > (bestEnd - bestStart)) {
            bestStart = i;
            bestEnd = end;
          }
          i = end;
          continue;
        }
      }
      i++;
    }
    if (bestStart < 0) {
      throw new Error('No embedded JPEG preview found inside this RAW file');
    }
    return new Blob([u8.subarray(bestStart, bestEnd)], { type: 'image/jpeg' });
  }

  // --- CIEDE2000 Delta-E evaluator between two 33^3 LUTs (samples 17^3 = 4,913 points) ---
  function srgbToLab(r, g, b) {
    const lr = r <= 0.04045 ? r / 12.92 : Math.pow((r + 0.055) / 1.055, 2.4);
    const lg = g <= 0.04045 ? g / 12.92 : Math.pow((g + 0.055) / 1.055, 2.4);
    const lb = b <= 0.04045 ? b / 12.92 : Math.pow((b + 0.055) / 1.055, 2.4);
    const x = (0.4124564 * lr + 0.3575761 * lg + 0.1804375 * lb) / 0.95047;
    const y = (0.2126729 * lr + 0.7151522 * lg + 0.0721750 * lb);
    const z = (0.0193339 * lr + 0.1191920 * lg + 0.9503041 * lb) / 1.08883;
    const f = t => t > 0.008856 ? Math.cbrt(t) : (7.787 * t + 16.0 / 116.0);
    const fx = f(x), fy = f(y), fz = f(z);
    return [116.0 * fy - 16.0, 500.0 * (fx - fy), 200.0 * (fy - fz)];
  }

  function ciede2000(lab1, lab2) {
    const L1 = lab1[0], a1 = lab1[1], b1 = lab1[2];
    const L2 = lab2[0], a2 = lab2[1], b2 = lab2[2];
    const C1 = Math.hypot(a1, b1), C2 = Math.hypot(a2, b2);
    const Cbar = 0.5 * (C1 + C2);
    const Cbar7 = Math.pow(Cbar, 7);
    const G = 0.5 * (1.0 - Math.sqrt(Cbar7 / (Cbar7 + 6103515625.0)));
    const a1p = a1 * (1.0 + G), a2p = a2 * (1.0 + G);
    const C1p = Math.hypot(a1p, b1), C2p = Math.hypot(a2p, b2);
    const h1p = (C1p < 1e-12) ? 0.0 : ((Math.atan2(b1, a1p) * 180 / Math.PI) + 360) % 360;
    const h2p = (C2p < 1e-12) ? 0.0 : ((Math.atan2(b2, a2p) * 180 / Math.PI) + 360) % 360;
    const dLp = L2 - L1;
    const dCp = C2p - C1p;
    let dhp = 0.0;
    if (C1p * C2p > 1e-12) {
      const dh = h2p - h1p;
      if (Math.abs(dh) <= 180) dhp = dh;
      else if (dh > 180) dhp = dh - 360;
      else dhp = dh + 360;
    }
    const dHp = 2.0 * Math.sqrt(C1p * C2p) * Math.sin((dhp * Math.PI) / 360.0);
    const Lbarp = 0.5 * (L1 + L2);
    const Cbarp = 0.5 * (C1p + C2p);
    let hbarp = h1p + h2p;
    if (C1p * C2p > 1e-12) {
      if (Math.abs(h1p - h2p) <= 180) hbarp *= 0.5;
      else if (h1p + h2p < 360) hbarp = (hbarp + 360) * 0.5;
      else hbarp = (hbarp - 360) * 0.5;
    }
    const rad = Math.PI / 180.0;
    const T = 1.0 - 0.17 * Math.cos((hbarp - 30) * rad) + 0.24 * Math.cos(2 * hbarp * rad) +
              0.32 * Math.cos((3 * hbarp + 6) * rad) - 0.20 * Math.cos((4 * hbarp - 63) * rad);
    const dTheta = 30.0 * Math.exp(-Math.pow((hbarp - 275.0) / 25.0, 2));
    const Cbarp7 = Math.pow(Cbarp, 7);
    const Rc = 2.0 * Math.sqrt(Cbarp7 / (Cbarp7 + 6103515625.0));
    const Lm50 = Lbarp - 50.0;
    const Sl = 1.0 + (0.015 * Lm50 * Lm50) / Math.sqrt(20.0 + Lm50 * Lm50);
    const Sc = 1.0 + 0.045 * Cbarp;
    const Sh = 1.0 + 0.015 * Cbarp * T;
    const Rt = -Math.sin(2.0 * dTheta * rad) * Rc;
    return Math.sqrt(
      Math.pow(dLp / Sl, 2) + Math.pow(dCp / Sc, 2) + Math.pow(dHp / Sh, 2) + Rt * (dCp / Sc) * (dHp / Sh)
    );
  }

  function compareLutsDE00(lutA, lutB) {
    // Subsample every 2nd lattice point -> 17^3 = 4,913 points (~12ms)
    const errs = new Float64Array(17 * 17 * 17);
    let k = 0;
    for (let bi = 0; bi < 33; bi += 2) {
      for (let gi = 0; gi < 33; gi += 2) {
        for (let ri = 0; ri < 33; ri += 2) {
          const p = (bi * 1089 + gi * 33 + ri) * 3;
          const la = srgbToLab(lutA[p], lutA[p + 1], lutA[p + 2]);
          const lb = srgbToLab(lutB[p], lutB[p + 1], lutB[p + 2]);
          errs[k++] = ciede2000(la, lb);
        }
      }
    }
    let sum = 0;
    for (let i = 0; i < errs.length; i++) sum += errs[i];
    errs.sort();
    return {
      mean: sum / errs.length,
      p95: errs[Math.floor(errs.length * 0.95)],
      max: errs[errs.length - 1],
      count: errs.length,
    };
  }

  const api = {
    crc32,
    getBaseLinear33,
    computeEffectiveParams,
    bakeRecipeCube33,
    applyLut33ToImageData,
    unpackBundle,
    packBundleV2,
    parseZveLookJson,
    parseCubeText,
    autoAlignCubeEv,
    extractEmbeddedJpegFromRaw,
    compareLutsDE00,
    STOCK_GAMMA: D.STOCK_GAMMA,
    SUB0_AXIS,
    SUB1_AXIS,
    MAX_PACK_SLOTS,
  };

  if (typeof module !== 'undefined' && module.exports) module.exports = api;
  root.ZVE10Engine = api;
})(typeof window !== 'undefined' ? window : globalThis);
