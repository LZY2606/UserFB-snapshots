'use strict';
/*
 * tests/bframes.cjs
 *
 * Regression suite for JSMpeg.Decoder.MPEG1Video with decodeBFrames:true.
 *
 * The file is a registry of {group, name, run(check)} cases consumed by
 * task_support/target-driver.cjs. All streams are constructed here with a
 * small MPEG-1 bit writer; expected pixels are computed by an independent
 * oracle that implements the selected reference and the MPEG-1 interpolation /
 * dequantization formulas directly (it never calls the production decoder).
 * The 48x32 fixtures/bframes.m1v + fixtures/bframes.yuv material is checked
 * against the independent reference decode with the task's tolerance.
 */

const fs = require('node:fs');
const path = require('node:path');
const crypto = require('node:crypto');
const assert = require('node:assert/strict');
const loadJSMpeg = require('../task_support/load.cjs');

const REPO_ROOT = path.join(__dirname, '..');
const FIXTURES = path.join(REPO_ROOT, 'fixtures');

// ---------------------------------------------------------------------------
// MPEG-1 VLC codewords (value -> bit string), extracted from the format tables
// and the MPEG-1 syntax. Used only to ENCODE test streams.
// ---------------------------------------------------------------------------

const CODE = {
  mbTypeB: { 1: '00011', 4: '010', 6: '011', 8: '0010', 10: '0011', 12: '10', 14: '11',
    17: '000001', 22: '000010', 26: '000011', 30: '00010' },
  mbTypeP: { 1: '00011', 2: '01', 8: '001', 10: '1', 17: '000001', 18: '00001', 26: '00010' },
  mbTypeI: { 1: '1', 17: '01' },
  addr: { 1: '1', 2: '011', 3: '010', 4: '0011', 5: '0010', 6: '00011', 7: '00010' },
  motion: { 0: '1', 1: '010', '-1': '011', 2: '0010', '-2': '0011', 3: '00010', '-3': '00011',
    4: '0000110', '-4': '0000111', 5: '00001010', '-5': '00001011', 6: '0000000', '-6': '00001001',
    7: '00000110', '-7': '00000111', 8: '0000010110', '-8': '0000010111', 9: '0000010100', '-9': '0000010101',
    10: '0000010010', '-10': '0000010011' },
  cbp: { 1: '01011', 2: '01001', 4: '1101', 8: '1100', 16: '1011', 32: '1010', 60: '111', 63: '001100' },
  dcY: { 0: '100', 1: '00', 2: '01', 3: '101', 4: '110', 5: '1110', 6: '11110', 7: '111110', 8: '1111110' },
  dcC: { 0: '00', 1: '01', 2: '10', 3: '110', 4: '1110', 5: '11110', 6: '111110', 7: '1111110', 8: '11111110' },
  eob: '10'
};

class BitWriter {
  constructor() { this.chunks = []; this.cur = 0; this.n = 0; }
  bit(b) {
    this.cur = (this.cur << 1) | (b & 1);
    this.n++;
    if (this.n === 8) { this.chunks.push(Buffer.from([this.cur & 255])); this.cur = 0; this.n = 0; }
  }
  bits(v, count) { for (let k = count - 1; k >= 0; k--) this.bit((v >> k) & 1); }
  code(s) { for (const c of String(s)) this.bit(c === '1' ? 1 : 0); }
  alignZero() { while (this.n) this.bit(0); }
  raw(arr) { this.alignZero(); this.chunks.push(Buffer.from(arr)); }
  startCode(code) { this.raw([0, 0, 1, code]); }
  finish() { this.alignZero(); return Buffer.concat(this.chunks); }
}

function bitLength(v) { return 32 - Math.clz32(Math.abs(v)); }

function writeDC(bw, table, diff) {
  if (diff === 0) { bw.code(table[0]); return; }
  const size = bitLength(diff);
  bw.code(table[size]);
  if (diff > 0) bw.bits(diff, size);
  else bw.bits(diff - 1 + (1 << size), size);
}

function writeMotionComponent(bw, m, fCode) {
  bw.code(CODE.motion[m.code]);
  const F = 1 << (fCode - 1);
  if (m.code !== 0 && F !== 1) bw.bits(m.r, fCode - 1);
}

// Decoded motion delta from a motion_code + optional residual (MPEG-1).
function motionDelta(m, fCode) {
  const code = m.code;
  const F = 1 << (fCode - 1);
  if (code !== 0 && F !== 1) {
    const rSize = fCode - 1;
    let d = ((Math.abs(code) - 1) << rSize) + m.r + 1;
    if (code < 0) d = -d;
    return d;
  }
  return code;
}

function wrapPredictor(p, fCode) {
  const F = 1 << (fCode - 1);
  if (p > (F << 4) - 1) p -= F << 5;
  else if (p < (-F) << 4) p += F << 5;
  return p;
}

/**
 * buildStream(spec)
 * spec = { width, height, frCode=3 (25fps), pictures: [
 *   { tr, type:'I'|'P'|'B', fullFw?, fCodeFw?, fullBw?, fCodeBw?,
 *     slices: [ { code?, row?, qscale?, cells: [ event ] } ] } ] }
 * Event = { col?, intra:[y0,y1,y2,y3,Cb,Cr], quant? }
 *       | { col?, inter:{ dir:'fw'|'bw'|'bi',
 *                          fw:{h:{code,r},v:{code,r}}, bw:{...},
 *                          quant?, residual?:{sign:1|-1,qscale?} } }
 * Address increments are derived from event columns; columns between events
 * are address-increment skipped macroblocks.
 */
function buildStream(spec) {
  const bw = new BitWriter();
  const W = spec.width, H = spec.height;
  const mbW = (W + 15) >> 4;

  bw.startCode(0xB3); // sequence header
  bw.bits(W, 12);
  bw.bits(H, 12);
  bw.bits(1, 4);            // aspect ratio
  bw.bits(spec.frCode || 3, 4); // frame rate code 3 -> 25 fps
  bw.bits(0x3ffff, 18);     // bitrate
  bw.bit(1);               // marker
  bw.bits(3, 10);          // vbv buffer size
  bw.bit(0);               // constrained parameters
  bw.bit(0);               // no custom intra quant matrix
  bw.bit(0);               // no custom non-intra quant matrix

  for (const pic of spec.pictures) {
    bw.startCode(0x00);    // picture header
    bw.bits(pic.tr, 10);
    bw.bits(pic.type === 'I' ? 1 : pic.type === 'P' ? 2 : 3, 3);
    bw.bits(0xffff, 16);   // vbv_delay
    if (pic.type === 'P') {
      bw.bit(pic.fullFw ? 1 : 0);
      bw.bits(pic.fCodeFw || 1, 3);
    } else if (pic.type === 'B') {
      bw.bit(pic.fullFw ? 1 : 0); bw.bits(pic.fCodeFw || 1, 3);
      bw.bit(pic.fullBw ? 1 : 0); bw.bits(pic.fCodeBw || 1, 3);
    }

    pic.slices.forEach((slice, si) => {
      const sliceCode = slice.code || (si + 1);
      bw.startCode(sliceCode);
      bw.bits(slice.qscale || 8, 5);
      bw.bit(0); // no extra slice information

      const row = slice.row !== undefined ? slice.row : (sliceCode - 1);
      const baseAddr = row * mbW - 1;
      let prevAddr = baseAddr;
      let predY = 128, predC4 = 128, predC5 = 128;
      const resetDC = () => { predY = predC4 = predC5 = 128; };

      const events = slice.cells;
      for (let ei = 0; ei < events.length; ei++) {
        const cell = events[ei];
        const col = cell.col !== undefined ? cell.col : ei;
        const addr = row * mbW + col;
        const inc = addr - prevAddr;
        if (!(inc in CODE.addr)) throw new Error('address increment not encodable: ' + inc);
        bw.code(CODE.addr[inc]);
        prevAddr = addr;
        if (inc > 1) resetDC(); // skipped MBs reset DC predictors

        if (cell.intra) {
          const hasQuant = !!cell.quant;
          let intraCode, quantIntraCode;
          if (pic.type === 'I') { intraCode = CODE.mbTypeI[1]; quantIntraCode = CODE.mbTypeI[17]; }
          else if (pic.type === 'P') { intraCode = CODE.mbTypeP[1]; quantIntraCode = CODE.mbTypeP[17]; }
          else { intraCode = CODE.mbTypeB[1]; quantIntraCode = CODE.mbTypeB[17]; }
          bw.code(hasQuant ? quantIntraCode : intraCode);
          if (hasQuant) bw.bits(cell.quant, 5);

          const dc = cell.intra;
          for (let b = 0; b < 6; b++) {
            const table = b < 4 ? CODE.dcY : CODE.dcC;
            const predictor = b < 4 ? predY : (b === 4 ? predC4 : predC5);
            writeDC(bw, table, dc[b] - predictor);
            if (b < 4) predY = dc[b];
            else if (b === 4) predC4 = dc[b];
            else predC5 = dc[b];
            bw.code(CODE.eob);
          }
          continue;
        }

        const it = cell.inter;
        resetDC();
        const hasFw = it.dir === 'fw' || it.dir === 'bi';
        const hasBw = it.dir === 'bw' || it.dir === 'bi';
        const hasRes = !!it.residual;
        const hasQuant = !!(it.residual && it.residual.qscale) || !!it.quant;
        let type = 0;
        if (hasQuant) type |= 0x10;
        if (hasFw) type |= 0x08;
        if (hasBw) type |= 0x04;
        if (hasRes) type |= 0x02;
        const typeTable = pic.type === 'P' ? CODE.mbTypeP : CODE.mbTypeB;
        if (!(type in typeTable)) throw new Error('mb type 0x' + type.toString(16) + ' not in ' + pic.type + ' table');
        bw.code(typeTable[type]);
        if (hasQuant) bw.bits(it.quant || it.residual.qscale, 5);

        if (hasFw) {
          writeMotionComponent(bw, it.fw.h, pic.fCodeFw || 1);
          writeMotionComponent(bw, it.fw.v, pic.fCodeFw || 1);
        }
        if (hasBw) {
          writeMotionComponent(bw, it.bw.h, pic.fCodeBw || 1);
          writeMotionComponent(bw, it.bw.v, pic.fCodeBw || 1);
        }

        if (hasRes) {
          bw.code(CODE.cbp[32]); // only block 0 (top-left luma) coded
          bw.code('1');          // DCT coeff (run=0, level=1) prefix
          bw.bit(it.residual.sign < 0 ? 1 : 0); // sign
          bw.code(CODE.eob);     // EOB discriminator bits '10'
        }
      }
      bw.alignZero();
    });
  }
  return bw.finish();
}

// ---------------------------------------------------------------------------
// Independent oracle: plain Uint8 planes + the MPEG-1 interpolation / motion /
// dequant formulas. This is deliberately separate from src/mpeg1.js.
// ---------------------------------------------------------------------------

function makePlanes(W, H) {
  const mbW = (W + 15) >> 4, mbH = (H + 15) >> 4;
  const cW = mbW * 16, cH = mbH * 16, hW = mbW * 8, hH = mbH * 8;
  return { W: cW, H: cH, hW, hH,
    y: new Uint8Array(cW * cH), cb: new Uint8Array(hW * hH), cr: new Uint8Array(hW * hH) };
}

function oracleSample(ref, stride, px, py, mx, my) {
  const hx = mx >> 1, hy = my >> 1;
  const ox = (mx & 1) !== 0, oy = (my & 1) !== 0;
  const x = px + hx, y = py + hy, i = y * stride + x;
  if (!ox) {
    if (!oy) return ref[i];
    return (ref[i] + ref[i + stride] + 1) >> 1;
  }
  if (!oy) return (ref[i] + ref[i + 1] + 1) >> 1;
  return (ref[i] + ref[i + 1] + ref[i + stride] + ref[i + stride + 1] + 2) >> 2;
}

function clamp8(v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

function oracleMV(m, pred, fCode, fullPel) {
  let p = wrapPredictor(pred + motionDelta(m, fCode), fCode);
  let mv = p;
  if (fullPel) mv <<= 1;
  return { pred: p, mv };
}

function oraclePredict(target, refs, col, row, s) {
  const mbX = col << 4, mbY = row << 4, cX = col << 3, cY = row << 3;
  const useFw = s.useFw && refs.fw, useBw = s.useBw && refs.bw;
  for (let j = 0; j < 16; j++) for (let i = 0; i < 16; i++) {
    const px = mbX + i, py = mbY + j;
    let v;
    if (useFw && useBw) {
      const a = oracleSample(refs.fw.y, target.W, px, py, s.fwH, s.fwV);
      const b = oracleSample(refs.bw.y, target.W, px, py, s.bwH, s.bwV);
      v = (a + b + 1) >> 1;
    } else if (useFw) {
      v = oracleSample(refs.fw.y, target.W, px, py, s.fwH, s.fwV);
    } else {
      v = oracleSample(refs.bw.y, target.W, px, py, s.bwH, s.bwV);
    }
    target.y[py * target.W + px] = v;
  }
  for (let j = 0; j < 8; j++) for (let i = 0; i < 8; i++) {
    const px = cX + i, py = cY + j;
    const fH = s.fwH / 2, fV = s.fwV / 2, bH = s.bwH / 2, bV = s.bwV / 2;
    if (useFw && useBw) {
      target.cb[py * target.hW + px] =
        (oracleSample(refs.fw.cb, target.hW, px, py, fH, fV) +
         oracleSample(refs.bw.cb, target.hW, px, py, bH, bV) + 1) >> 1;
      target.cr[py * target.hW + px] =
        (oracleSample(refs.fw.cr, target.hW, px, py, fH, fV) +
         oracleSample(refs.bw.cr, target.hW, px, py, bH, bV) + 1) >> 1;
    } else if (useFw) {
      target.cb[py * target.hW + px] = oracleSample(refs.fw.cb, target.hW, px, py, fH, fV);
      target.cr[py * target.hW + px] = oracleSample(refs.fw.cr, target.hW, px, py, fH, fV);
    } else {
      target.cb[py * target.hW + px] = oracleSample(refs.bw.cb, target.hW, px, py, bH, bV);
      target.cr[py * target.hW + px] = oracleSample(refs.bw.cr, target.hW, px, py, bH, bV);
    }
  }
}

function oracleDecode(spec) {
  const W = spec.width, H = spec.height;
  const refByTR = new Map();
  const display = [];
  const decodeTR = [];

  for (const pic of spec.pictures) {
    decodeTR.push(pic.tr);
    const target = makePlanes(W, H);

    let fwRef = null, bwRef = null, latestRef = null;
    if (pic.type === 'P') {
      const refs = [...refByTR.values()];
      latestRef = refs.length ? refs[refs.length - 1] : null;
    } else if (pic.type === 'B') {
      for (const [tr, pl] of refByTR) {
        if (tr < pic.tr && (!fwRef || tr > fwRef._tr)) { fwRef = pl; fwRef._tr = tr; }
        if (tr > pic.tr && (!bwRef || tr < bwRef._tr)) { bwRef = pl; bwRef._tr = tr; }
      }
    }

    for (let si = 0; si < pic.slices.length; si++) {
      const slice = pic.slices[si];
      const row = slice.row !== undefined ? slice.row : ((slice.code || (si + 1)) - 1);
      const pred = { pFwH: 0, pFwV: 0, pBwH: 0, pBwV: 0 };
      let lastInter = null;
      let prevCol = -1;

      for (let ei = 0; ei < slice.cells.length; ei++) {
        const cell = slice.cells[ei];
        const col = cell.col !== undefined ? cell.col : ei;

        // Address-increment skipped MBs inherit the previous inter mode.
        for (let k = prevCol + 1; k < col; k++) {
          const skipSpec = lastInter || { useFw: true, useBw: false, fwH: 0, fwV: 0, bwH: 0, bwV: 0 };
          oraclePredict(target, { fw: fwRef || latestRef, bw: bwRef }, k, row, skipSpec);
        }
        prevCol = col;

        if (cell.intra) {
          const d = cell.intra;
          for (let by = 0; by < 2; by++) for (let bx = 0; bx < 2; bx++) {
            const val = d[by * 2 + bx];
            for (let j = 0; j < 8; j++) for (let i = 0; i < 8; i++)
              target.y[(row * 16 + by * 8 + j) * target.W + (col * 16 + bx * 8 + i)] = val;
          }
          for (let j = 0; j < 8; j++) for (let i = 0; i < 8; i++) {
            target.cb[(row * 8 + j) * target.hW + (col * 8 + i)] = d[4];
            target.cr[(row * 8 + j) * target.hW + (col * 8 + i)] = d[5];
          }
          pred.pFwH = pred.pFwV = pred.pBwH = pred.pBwV = 0;
          continue;
        }

        const it = cell.inter;
        const fCodeFw = pic.fCodeFw || 1, fCodeBw = pic.fCodeBw || 1;
        const s = { useFw: false, useBw: false, fwH: 0, fwV: 0, bwH: 0, bwV: 0 };
        if (it.dir === 'fw' || it.dir === 'bi') {
          const h = oracleMV(it.fw.h, pred.pFwH, fCodeFw, !!pic.fullFw); pred.pFwH = h.pred; s.fwH = h.mv;
          const v = oracleMV(it.fw.v, pred.pFwV, fCodeFw, !!pic.fullFw); pred.pFwV = v.pred; s.fwV = v.mv;
          s.useFw = true;
        }
        if (it.dir === 'bw' || it.dir === 'bi') {
          const h = oracleMV(it.bw.h, pred.pBwH, fCodeBw, !!pic.fullBw); pred.pBwH = h.pred; s.bwH = h.mv;
          const v = oracleMV(it.bw.v, pred.pBwV, fCodeBw, !!pic.fullBw); pred.pBwV = v.pred; s.bwV = v.mv;
          s.useBw = true;
        }
        const refs = pic.type === 'P' ? { fw: latestRef, bw: null } : { fw: fwRef, bw: bwRef };
        oraclePredict(target, refs, col, row, s);

        if (it.residual) {
          const q = it.residual.qscale || it.quant || slice.qscale || 8;
          let L = it.residual.sign;
          L <<= 1;
          L += (L < 0 ? -1 : 1);
          L = (L * q * 16) >> 4;
          if ((L & 1) === 0) L -= L > 0 ? 1 : -1;
          const add = (L * 32 + 128) >> 8;
          for (let j = 0; j < 8; j++) for (let i = 0; i < 8; i++) {
            const idx = (row * 16 + j) * target.W + (col * 16 + i);
            target.y[idx] = clamp8(target.y[idx] + add);
          }
        }
        lastInter = s;
      }
    }

    if (pic.type === 'I' || pic.type === 'P') refByTR.set(pic.tr, target);
    display.push({ tr: pic.tr, y: target.y, cb: target.cb, cr: target.cr });
  }
  display.sort((a, b) => a.tr - b.tr);
  return { display, decodeTR };
}

// ---------------------------------------------------------------------------
// Test harness
// ---------------------------------------------------------------------------

function runSpec(spec, opts = {}) {
  const J = loadJSMpeg();
  const data = buildStream(spec);
  const frames = [];
  const decodeOrder = [];
  const cbTimes = [];
  const dec = new J.Decoder.MPEG1Video({
    decodeFirstFrame: false,
    decodeBFrames: opts.b !== false,
    onVideoDecode(d) { cbTimes.push(d.currentTime); }
  });
  if (opts.wrap) {
    const proto = J.Decoder.MPEG1Video.prototype;
    const orig = proto.decodeNextPictureB;
    proto.decodeNextPictureB = function () {
      const e = orig.call(this);
      if (e) decodeOrder.push({ tr: e.tr, type: e.type });
      return e;
    };
  }
  dec.connect({
    resize() { if (opts.onResize) opts.onResize.apply(null, arguments); },
    render(y, cr, cb) {
      // Copy immediately: plane sets are recycled by the decoder.
      frames.push({ y: Uint8Array.from(y), cr: Uint8Array.from(cr), cb: Uint8Array.from(cb) });
    }
  });
  dec.write(opts.pts || 0, data);
  if (opts.finish !== false) dec.finish();
  const times = [];
  let calls = 0;
  while (dec.decode()) {
    calls++;
    times.push(dec.currentTime);
    if (calls > 100) throw new Error('decode loop runaway');
  }
  return { J, dec, frames, decodeOrder, cbTimes, times, calls, data };
}

function checkExactFrames(check, got, expected, label) {
  check(got.length === expected.length, `${label}: delivered ${got.length} frames, oracle ${expected.length}`);
  for (let f = 0; f < expected.length; f++) {
    const g = got[f], e = expected[f];
    check(!!g, `${label} frame ${f} delivered`);
    if (!g) continue;
    for (const k of ['y', 'cb', 'cr']) {
      const gp = g[k], ep = e[k];
      check(gp.length === ep.length, `${label} f${f} tr=${e.tr} ${k} plane length`);
      let mism = 0, first = -1, gv = 0, ev = 0;
      for (let i = 0; i < ep.length; i++) {
        if (gp[i] !== ep[i]) { mism++; if (first < 0) { first = i; gv = gp[i]; ev = ep[i]; } }
      }
      check(mism === 0,
        `${label} f${f} tr=${e.tr} ${k} byte-exact vs independent oracle` +
        (mism ? ` (${mism}/${ep.length} diff, first@${first} got=${gv} exp=${ev})` : ''));
    }
  }
}

function checkTimeRule(check, times, n, frameRate, ptsOrigin, label) {
  const fr = frameRate || 25;
  const origin = ptsOrigin || 0;
  check(times.length === n, `${label}: ${n} time samples (got ${times.length})`);
  for (let i = 0; i < n; i++) {
    check(Math.abs(times[i] - (origin + (i + 1) / fr)) < 1e-9,
      `${label}: currentTime after delivery ${i + 1} = ${origin + (i + 1) / fr} (got ${times[i]})`);
  }
}

function readFixture(name) { return fs.readFileSync(path.join(FIXTURES, name)); }

function fixtureFrameErrors(frames, refYUV) {
  let max = 0, sum = 0, count = 0;
  frames.forEach((fr, f) => {
    const planes = [fr.y, fr.cb, fr.cr]; // render args are (Y, Cr, Cb); ref layout is Y/Cb/Cr
    let offset = f * 2304;
    for (const p of planes) for (const x of p) {
      const e = Math.abs(x - refYUV[offset++]);
      if (e > max) max = e;
      sum += e; count++;
    }
  });
  return { max, mean: sum / count, count };
}

// ---------------------------------------------------------------------------
// Stream specs reused by cases (all tr sets are contiguous in display order).
// ---------------------------------------------------------------------------

const SPEC_FW_PHASES = {
  width: 64, height: 16,
  pictures: [
    { tr: 0, type: 'I', slices: [{ cells: [
      { col: 0, intra: [40, 60, 80, 100, 120, 140] },
      { col: 1, intra: [110, 130, 150, 170, 60, 200] },
      { col: 2, intra: [200, 180, 160, 140, 90, 50] },
      { col: 3, intra: [30, 50, 70, 90, 160, 110] } ] }] },
    { tr: 1, type: 'B', fCodeFw: 1, fCodeBw: 1, slices: [{ cells: [
      { col: 0, inter: { dir: 'fw', fw: { h: { code: 2 }, v: { code: 0 } } } },
      { col: 1, inter: { dir: 'fw', fw: { h: { code: 1 }, v: { code: 0 } } } },
      { col: 2, inter: { dir: 'fw', fw: { h: { code: -1 }, v: { code: -1 } } } },
      { col: 3, inter: { dir: 'fw', fw: { h: { code: 0 }, v: { code: 2 } } } } ] }] }
  ]
};

const SPEC_BI_HALF = {
  width: 16, height: 16,
  pictures: [
    { tr: 0, type: 'I', slices: [{ cells: [{ intra: [100, 120, 140, 160, 90, 170] }] }] },
    { tr: 2, type: 'P', fCodeFw: 1, slices: [{ cells: [{ intra: [200, 180, 160, 140, 110, 150] }] }] },
    { tr: 1, type: 'B', fCodeFw: 1, fCodeBw: 1, slices: [{ cells: [{ inter: {
      dir: 'bi',
      fw: { h: { code: 1 }, v: { code: -1 } },
      bw: { h: { code: -1 }, v: { code: 1 } } } }] }] }
  ]
};

const SPEC_FULLPEL_FCODE = {
  width: 16, height: 16,
  pictures: [
    { tr: 0, type: 'I', slices: [{ cells: [{ intra: [50, 70, 90, 110, 130, 150] }] }] },
    { tr: 2, type: 'P', fCodeFw: 1, slices: [{ cells: [{ intra: [210, 190, 170, 150, 100, 80] }] }] },
    { tr: 1, type: 'B', fCodeFw: 2, fullFw: true, fCodeBw: 3, fullBw: false, slices: [{ cells: [{ inter: {
      dir: 'bi',
      fw: { h: { code: 1, r: 1 }, v: { code: 0 } },
      bw: { h: { code: 2, r: 0 }, v: { code: 1, r: 2 } } } }] }] }
  ]
};

const SPEC_WRAP = {
  width: 32, height: 16,
  pictures: [
    { tr: 0, type: 'I', slices: [{ cells: [
      { col: 0, intra: [10, 20, 30, 40, 128, 128] },
      { col: 1, intra: [240, 230, 220, 210, 128, 128] } ] }] },
    { tr: 1, type: 'B', fCodeFw: 1, fCodeBw: 1, slices: [{ cells: [
      { col: 0, inter: { dir: 'fw', fw: { h: { code: 10 }, v: { code: 0 } } } },
      { col: 1, inter: { dir: 'fw', fw: { h: { code: 10 }, v: { code: 0 } } } } ] }] }
  ]
};

const SPEC_SKIP = {
  width: 64, height: 16,
  pictures: [
    { tr: 0, type: 'I', slices: [{ cells: [
      { col: 0, intra: [100, 100, 100, 100, 128, 128] },
      { col: 1, intra: [200, 200, 200, 200, 128, 128] },
      { col: 2, intra: [60, 60, 60, 60, 128, 128] },
      { col: 3, intra: [180, 180, 180, 180, 128, 128] } ] }] },
    { tr: 1, type: 'B', fCodeFw: 1, fCodeBw: 1, slices: [{ cells: [
      { col: 0, inter: { dir: 'fw', fw: { h: { code: 3 }, v: { code: 1 } } } },
      { col: 3, inter: { dir: 'fw', fw: { h: { code: -2 }, v: { code: 0 } } } } ] }] }
  ]
};

const SPEC_SLICE_RESET = {
  width: 32, height: 32,
  pictures: [
    { tr: 0, type: 'I', slices: [
      { cells: [ { col: 0, intra: [10, 20, 30, 40, 128, 128] },
                 { col: 1, intra: [240, 230, 220, 210, 128, 128] } ] },
      { cells: [ { col: 0, intra: [11, 21, 31, 41, 128, 128] },
                 { col: 1, intra: [239, 229, 219, 209, 128, 128] } ] } ] },
    { tr: 1, type: 'B', fCodeFw: 1, fCodeBw: 1, slices: [
      { cells: [ { col: 0, inter: { dir: 'fw', fw: { h: { code: 10 }, v: { code: 0 } } } },
                 { col: 1, inter: { dir: 'fw', fw: { h: { code: 10 }, v: { code: 0 } } } } ] },
      { cells: [ { col: 0, inter: { dir: 'fw', fw: { h: { code: 10 }, v: { code: 0 } } } },
                 { col: 1, inter: { dir: 'fw', fw: { h: { code: 10 }, v: { code: 0 } } } } ] } ] }
  ]
};

const SPEC_INTRA_RESIDUAL = {
  width: 32, height: 16,
  pictures: [
    { tr: 0, type: 'I', slices: [{ cells: [
      { col: 0, intra: [70, 90, 110, 130, 120, 140] },
      { col: 1, intra: [150, 170, 190, 210, 100, 60] } ] }] },
    { tr: 2, type: 'P', fCodeFw: 1, slices: [{ cells: [
      { col: 0, intra: [200, 190, 180, 170, 110, 90] },
      { col: 1, intra: [40, 60, 80, 100, 150, 130] } ] }] },
    { tr: 1, type: 'B', fCodeFw: 1, fCodeBw: 1, slices: [{ cells: [
      { col: 0, intra: [123, 124, 125, 126, 128, 128] },
      { col: 1, inter: { dir: 'bi', quant: 10,
        fw: { h: { code: 1 }, v: { code: 0 } },
        bw: { h: { code: -1 }, v: { code: 0 } },
        residual: { sign: 1, qscale: 10 } } } ] }] }
  ]
};

const SPEC_REORDER_7 = {
  width: 16, height: 16,
  pictures: [
    { tr: 0, type: 'I', slices: [{ cells: [{ intra: [30, 60, 90, 120, 150, 180] }] }] },
    { tr: 3, type: 'P', fCodeFw: 1, slices: [{ cells: [
      { inter: { dir: 'fw', fw: { h: { code: 0 }, v: { code: 0 } } } } ] }] },
    { tr: 1, type: 'B', fCodeFw: 1, fCodeBw: 1, slices: [{ cells: [
      { inter: { dir: 'bi', fw: { h: { code: 1 }, v: { code: 0 } }, bw: { h: { code: -1 }, v: { code: 0 } } } } ] }] },
    { tr: 2, type: 'B', fCodeFw: 1, fCodeBw: 1, slices: [{ cells: [
      { inter: { dir: 'fw', fw: { h: { code: 0 }, v: { code: 1 } } } } ] }] },
    { tr: 6, type: 'P', fCodeFw: 1, slices: [{ cells: [
      { inter: { dir: 'fw', fw: { h: { code: 0 }, v: { code: 0 } } } } ] }] },
    { tr: 4, type: 'B', fCodeFw: 1, fCodeBw: 1, slices: [{ cells: [
      { inter: { dir: 'bi', fw: { h: { code: 0 }, v: { code: 0 } }, bw: { h: { code: 1 }, v: { code: 0 } } } } ] }] },
    { tr: 5, type: 'B', fCodeFw: 1, fCodeBw: 1, slices: [{ cells: [
      { inter: { dir: 'bw', bw: { h: { code: 0 }, v: { code: -1 } } } } ] }] }
  ]
};

const SPEC_DRAIN = {
  width: 16, height: 16,
  pictures: [
    { tr: 0, type: 'I', slices: [{ cells: [{ intra: [10, 20, 30, 40, 50, 60] }] }] },
    { tr: 2, type: 'P', fCodeFw: 1, slices: [{ cells: [{ intra: [200, 210, 220, 230, 240, 100] }] }] },
    { tr: 1, type: 'B', fCodeFw: 1, fCodeBw: 1, slices: [{ cells: [{ inter: { dir: 'bi',
      fw: { h: { code: 1 }, v: { code: 0 } }, bw: { h: { code: -1 }, v: { code: 0 } } } }] }] }
  ]
};

// Hand-computed half-pel boundary case (32x16, right MB samples a 0/255 edge
// with a -0.5 luma horizontal vector). Expected bytes are derived by hand in
// the case below, not from the oracle or the decoder.
const SPEC_HAND_EDGE = {
  width: 32, height: 16,
  pictures: [
    { tr: 0, type: 'I', slices: [{ cells: [
      { col: 0, intra: [0, 0, 0, 0, 128, 128] },
      { col: 1, intra: [255, 255, 255, 255, 128, 128] } ] }] },
    { tr: 1, type: 'B', fCodeFw: 1, fCodeBw: 1, slices: [{ cells: [
      { col: 0, inter: { dir: 'fw', fw: { h: { code: 0 }, v: { code: 0 } } } },
      { col: 1, inter: { dir: 'fw', fw: { h: { code: -1 }, v: { code: 0 } } } } ] }] }
  ]
};

// ---------------------------------------------------------------------------
// Registry
// ---------------------------------------------------------------------------

const cases = [
  // ===== prediction group ==================================================
  {
    group: 'prediction',
    name: 'uni-forward prediction: integer / +half / -half / vertical phases are byte-exact',
    run(check) {
      const ora = oracleDecode(SPEC_FW_PHASES);
      const r = runSpec(SPEC_FW_PHASES);
      check(r.calls === 2 && r.frames.length === 2, 'two frames delivered');
      checkExactFrames(check, r.frames, ora.display, 'fw-phases');
      checkTimeRule(check, r.times, 2, 25, 0, 'fw-phases');
      check(r.cbTimes.length === 2, 'one onVideoDecode callback per frame');
    }
  },
  {
    group: 'prediction',
    name: 'bidirectional prediction interpolates both sides then (a+b+1)>>1',
    run(check) {
      const ora = oracleDecode(SPEC_BI_HALF);
      const r = runSpec(SPEC_BI_HALF, { wrap: true });
      check(r.frames.length === 3, 'I0/P2/B1 stream yields 3 display frames');
      checkExactFrames(check, r.frames, ora.display, 'bi-half');
      check(JSON.stringify(r.decodeOrder.map(e => e.tr)) === JSON.stringify([0, 2, 1]),
        'decode order is I0/P2/B1 (got ' + r.decodeOrder.map(e => e.tr).join(',') + ')');
      checkTimeRule(check, r.times, 3, 25, 0, 'bi-half');
    }
  },
  {
    group: 'prediction',
    name: 'full_pel shift and different f_code residual expansion (f_code 2 and 3)',
    run(check) {
      const ora = oracleDecode(SPEC_FULLPEL_FCODE);
      const r = runSpec(SPEC_FULLPEL_FCODE);
      checkExactFrames(check, r.frames, ora.display, 'fullpel-fcode');
      // The fw component encodes raw delta 2 with full_pel -> 4 half-sample
      // units (2 full pixels); the bw H uses f_code=3 residual r=0 -> delta 5.
      const b = r.frames[1]; // display tr=1 is the B picture
      check(b !== undefined, 'B frame present');
      if (b) check(b.y.length === 256, '16x16 luma plane');
    }
  },
  {
    group: 'prediction',
    name: 'motion differential accumulation wraps at the f_code range',
    run(check) {
      const ora = oracleDecode(SPEC_WRAP);
      const r = runSpec(SPEC_WRAP);
      checkExactFrames(check, r.frames, ora.display, 'wrap');
      // Second MB predictor: 10 + 10 = 20, wraps 20 - 32 = -12 half-samples.
      const bFrame = r.frames[1];
      const expB = ora.display[1];
      check(!!bFrame, 'wrapped B frame delivered');
      if (bFrame) {
        let diffs = 0;
        for (let i = 0; i < expB.y.length; i++) if (bFrame.y[i] !== expB.y[i]) diffs++;
        check(diffs === 0, 'wrapped-vector reconstruction byte-exact (diffs=' + diffs + ')');
      }
    }
  },
  {
    group: 'prediction',
    name: 'consecutive address-increment skipped B macroblocks inherit last inter mode/vectors',
    run(check) {
      const ora = oracleDecode(SPEC_SKIP);
      const r = runSpec(SPEC_SKIP);
      checkExactFrames(check, r.frames, ora.display, 'b-skip-inherit');
      // Columns 1 and 2 of the B row must equal the inherited col-0 prediction
      // (vector H=3,V=1), not zero-vector P-style copies.
      const b = r.frames[1];
      check(!!b, 'skip B frame delivered');
      if (b) {
        const W = 64;
        // Col 1 MB origin x=16; its top-left sample comes from the inherited
        // (3,1) vector; assert the decoder plane matches the oracle everywhere.
        check(b.y.length === 1024, '64x16 luma plane size');
        const exp = ora.display[1].y;
        let diffs = 0;
        for (let i = 0; i < exp.length; i++) if (b.y[i] !== exp[i]) diffs++;
        check(diffs === 0, 'skipped columns inherited prediction exactly (diffs=' + diffs + ')');
      }
    }
  },
  {
    group: 'prediction',
    name: 'slice start resets motion predictors (two slices with independent wrap chains)',
    run(check) {
      const ora = oracleDecode(SPEC_SLICE_RESET);
      const r = runSpec(SPEC_SLICE_RESET);
      checkExactFrames(check, r.frames, ora.display, 'slice-reset');
      check(r.frames.length === 2, 'I + B frames');
    }
  },
  {
    group: 'prediction',
    name: 'B intra macroblock, quantizer-scale update and nonzero residual added once',
    run(check) {
      const ora = oracleDecode(SPEC_INTRA_RESIDUAL);
      const r = runSpec(SPEC_INTRA_RESIDUAL);
      checkExactFrames(check, r.frames, ora.display, 'b-intra-quant-residual');
      // The residual case uses qscale 10 with a +1 level -> the block-0 DC
      // shortcut adds exactly +4 to the predicted top-left 8x8 luma block.
      const b = r.frames[1]; // display order I(tr0), B(tr1), P(tr2)
      const expB = ora.display[1];
      check(!!b, 'B frame with intra + residual delivered');
      if (b) {
        check(b.y[0] === expB.y[0], 'residual pixel matches hand-formula oracle at (0,0): ' + b.y[0] + ' vs ' + expB.y[0]);
        let diffs = 0;
        for (let i = 0; i < expB.y.length; i++) if (b.y[i] !== expB.y[i]) diffs++;
        check(diffs === 0, 'quant-updated residual stream byte-exact (diffs=' + diffs + ')');
      }
    }
  },
  {
    group: 'prediction',
    name: 'hand-computed pure-DC half-pel boundary is byte-identical',
    run(check) {
      const r = runSpec(SPEC_HAND_EDGE);
      check(r.frames.length === 2, 'I and B frames');
      const iFrame = r.frames[0], bFrame = r.frames[1];
      // Hand-built expectations.
      const handIY = new Uint8Array(32 * 16);
      const handBY = new Uint8Array(32 * 16);
      const handC = new Uint8Array(16 * 8).fill(128);
      for (let j = 0; j < 16; j++) for (let i = 0; i < 32; i++) {
        handIY[j * 32 + i] = i < 16 ? 0 : 255;
        handBY[j * 32 + i] = i < 16 ? 0 : (i === 16 ? 128 : 255);
      }
      let iDiffs = 0, bDiffs = 0, cDiffs = 0;
      for (let i = 0; i < handIY.length; i++) if (iFrame.y[i] !== handIY[i]) iDiffs++;
      for (let i = 0; i < handBY.length; i++) if (bFrame.y[i] !== handBY[i]) bDiffs++;
      for (let i = 0; i < handC.length; i++) {
        if (bFrame.cb[i] !== handC[i]) cDiffs++;
        if (bFrame.cr[i] !== handC[i]) cDiffs++;
      }
      check(iDiffs === 0, 'hand I frame pure-DC pattern exact (diffs=' + iDiffs + ')');
      check(bDiffs === 0, 'hand B half-edge column 16 = (0+255+1)>>1 = 128 exact (diffs=' + bDiffs + ')');
      check(cDiffs === 0, 'chroma stays flat 128 for the quarter-derivation vector (diffs=' + cDiffs + ')');
      check(bFrame.y[16] === 128 && bFrame.y[15 * 32 + 16] === 128, 'edge half samples at top/bottom rows are 128');
      check(bFrame.y[0] === 0 && bFrame.y[31] === 255 && bFrame.y[17] === 255, 'surrounding integer samples unchanged');
    }
  },
  {
    group: 'prediction',
    name: 'attached 48x32 B-frame material matches independent Y/Cb/Cr reference within tolerance',
    run(check) {
      const J = loadJSMpeg();
      const data = readFixture('bframes.m1v');
      const ref = readFixture('bframes.yuv');
      const frames = [];
      let callbacks = 0;
      const dec = new J.Decoder.MPEG1Video({
        decodeFirstFrame: false, decodeBFrames: true,
        onVideoDecode() { callbacks++; }
      });
      dec.connect({
        resize(w, h) { check(w === 48 && h === 32, 'resize 48x32 (got ' + w + 'x' + h + ')'); },
        render(y, cr, cb) { frames.push({ y: Uint8Array.from(y), cr: Uint8Array.from(cr), cb: Uint8Array.from(cb) }); }
      });
      dec.write(0, data);
      dec.finish();
      let n = 0;
      while (dec.decode()) {
        n++;
        check(n <= 12, 'at most 12 deliveries');
        check(Math.abs(dec.currentTime - n / 25) < 1e-9, 'fixture time after ' + n + ' = ' + n / 25);
      }
      check(n === 12, 'exactly 12 successful decode() calls');
      check(frames.length === 12, '12 rendered frames in display order');
      check(callbacks === 12, '12 decode callbacks');
      const err = fixtureFrameErrors(frames, ref);
      check(err.max <= 4, 'external material max pixel error <= 4 (got ' + err.max + ')');
      check(err.mean <= 1, 'external material mean absolute error <= 1 (got ' + err.mean.toFixed(4) + ')');
      // Per-frame tolerance so an order swap would blow the global stats too.
      frames.forEach((fr, f) => {
        const per = fixtureFrameErrors([fr], Buffer.from(ref.subarray(f * 2304, (f + 1) * 2304)));
        check(per.max <= 4, 'frame ' + f + ' max error <= 4 (got ' + per.max + ')');
        check(per.mean <= 1, 'frame ' + f + ' mean error <= 1 (got ' + per.mean.toFixed(4) + ')');
      });
    }
  },

  // ===== reorder group =====================================================
  {
    group: 'reorder',
    name: 'decode order I0/P3/B1/B2/P6/B4/B5 is delivered as display 0..6 and P6 keeps the P3 reference chain',
    run(check) {
      const ora = oracleDecode(SPEC_REORDER_7);
      const r = runSpec(SPEC_REORDER_7, { wrap: true });
      check(JSON.stringify(r.decodeOrder.map(e => e.tr)) === JSON.stringify([0, 3, 1, 2, 6, 4, 5]),
        'exact decode-order sequence (got ' + r.decodeOrder.map(e => e.tr).join('/') + ')');
      check(r.frames.length === 7 && r.calls === 7, 'seven display frames / seven successful calls');
      // r.frames are delivered in display order; ora.display is sorted by tr.
      checkExactFrames(check, r.frames, ora.display, 'reorder-7');
      checkTimeRule(check, r.times, 7, 25, 0, 'reorder-7');
      check(r.cbTimes.length === 7, 'callback per delivered frame');
      // Display slot 3 is the tr=3 P picture (P3) and slot 6 is tr=6 (P6).
      // The oracle built P6 from its decode-order latest reference P3, and the
      // byte-exact comparison above proves the production chain matches; B
      // pictures never enter the reference chain.
      check(!!r.frames[3] && !!r.frames[6] && r.frames[6].y.length === 256, 'P3 and P6 positions present');
    }
  },
  {
    group: 'reorder',
    name: 'attached 12-frame stream is emitted in YUV display order with count-based timing',
    run(check) {
      const J = loadJSMpeg();
      const data = readFixture('bframes.m1v');
      const ref = readFixture('bframes.yuv');
      const decodeOrder = [];
      const proto = J.Decoder.MPEG1Video.prototype;
      const orig = proto.decodeNextPictureB;
      proto.decodeNextPictureB = function () {
        const e = orig.call(this);
        if (e) decodeOrder.push(e.tr);
        return e;
      };
      const frames = [];
      const dec = new J.Decoder.MPEG1Video({ decodeFirstFrame: false, decodeBFrames: true });
      dec.connect({ resize() {}, render(y, cr, cb) { frames.push({ y: Uint8Array.from(y), cr: Uint8Array.from(cr), cb: Uint8Array.from(cb) }); } });
      dec.write(0, data);
      dec.finish();
      let n = 0;
      while (dec.decode()) n++;
      check(JSON.stringify(decodeOrder) === JSON.stringify([0, 3, 1, 2, 6, 4, 5, 9, 7, 8, 11, 10]),
        'fixture decode order matches I/P/B interleaving (got ' + decodeOrder.join('/') + ')');
      check(n === 12 && frames.length === 12, '12 deliveries/renders');
      for (let f = 0; f < 12; f++) {
        const per = fixtureFrameErrors([frames[f]], Buffer.from(ref.subarray(f * 2304, (f + 1) * 2304)));
        check(per.max <= 4 && per.mean <= 1, 'display slot ' + f + ' matches reference YUV order (max=' + per.max + ', mae=' + per.mean.toFixed(3) + ')');
      }
      check(Math.abs(dec.currentTime - 12 / 25) < 1e-12, 'final currentTime = 12/25 (got ' + dec.currentTime + ')');
      // After exhaustion every further decode is false and time is frozen.
      const frozen = dec.currentTime;
      check(dec.decode() === false && dec.decode() === false, 'extra decode() returns false');
      check(dec.currentTime === frozen, 'time does not advance after exhaustion');
    }
  },

  // ===== compatibility group ===============================================
  {
    group: 'compatibility',
    name: 'decodeBFrames on the I/P-only fixture delivers the exact locked I/P pixel hashes',
    run(check) {
      const J = loadJSMpeg();
      const expected = JSON.parse(fs.readFileSync(path.join(REPO_ROOT, 'task_support', 'ip-hashes.json'), 'utf8'));
      const data = readFixture('ip.m1v');
      const dec = new J.Decoder.MPEG1Video({ decodeFirstFrame: false, decodeBFrames: true });
      const hashes = [];
      dec.connect({ resize() {}, render(y, cr, cb) {
        hashes.push(crypto.createHash('sha256').update(y).update(cr).update(cb).digest('hex'));
      } });
      dec.write(0, data);
      let n = 0;
      while (dec.decode()) n++;
      check(n === 12, 'ip.m1v yields 12 frames in B mode');
      check(hashes.length === 12, '12 hashes');
      check(JSON.stringify(hashes) === JSON.stringify(expected), 'I/P pixels identical to legacy baseline hashes');
      check(dec.planeSets.length === 3, 'B mode allocates three plane sets');
    }
  },
  {
    group: 'compatibility',
    name: 'default (decodeBFrames absent/false) keeps the original I/P path and two plane sets',
    run(check) {
      const J = loadJSMpeg();
      const data = readFixture('bframes.m1v');
      const dec = new J.Decoder.MPEG1Video({ decodeFirstFrame: false });
      check(dec.decodeBFrames === false, 'decodeBFrames defaults to false');
      const renders = [];
      let callbacks = 0;
      dec.connect({ resize() {}, render() { renders.push(1); } });
      dec.onDecodeCallback = function () { callbacks++; };
      dec.write(0, data);
      let n = 0;
      while (dec.decode()) n++;
      check(n === 12, 'legacy decode() still reports 12 picture steps');
      check(renders.length === 5, 'legacy path renders only the 5 I/P pictures (got ' + renders.length + ')');
      check(callbacks === 12, 'legacy callback fires per decode() call');
      check(dec.planeSets.length === 2, 'legacy path keeps two plane sets');
      // Explicit false is identical to the default.
      const dec2 = new J.Decoder.MPEG1Video({ decodeFirstFrame: false, decodeBFrames: false });
      check(dec2.decodeBFrames === false, 'explicit decodeBFrames:false stays off');
    }
  },
  {
    group: 'compatibility',
    name: 'two decoder instances interleaved on independent streams never share state',
    run(check) {
      const specA = { width: 16, height: 16, pictures: [
        { tr: 0, type: 'I', slices: [{ cells: [{ intra: [11, 22, 33, 44, 55, 66] }] }] },
        { tr: 1, type: 'B', fCodeFw: 1, fCodeBw: 1, slices: [{ cells: [
          { inter: { dir: 'fw', fw: { h: { code: 1 }, v: { code: 1 } } } }] }] } ] };
      const specB = { width: 16, height: 16, pictures: [
        { tr: 0, type: 'I', slices: [{ cells: [{ intra: [200, 190, 180, 170, 160, 150] }] }] },
        { tr: 1, type: 'B', fCodeFw: 1, fCodeBw: 1, slices: [{ cells: [
          { inter: { dir: 'fw', fw: { h: { code: -2 }, v: { code: 0 } } } }] }] } ] };
      const oraA = oracleDecode(specA), oraB = oracleDecode(specB);
      const JA = loadJSMpeg(), JB = loadJSMpeg();
      function make(J, spec) {
        const frames = [];
        const dec = new J.Decoder.MPEG1Video({ decodeFirstFrame: false, decodeBFrames: true });
        dec.connect({ resize() {}, render(y, cr, cb) { frames.push({ y: Uint8Array.from(y), cr: Uint8Array.from(cr), cb: Uint8Array.from(cb) }); } });
        dec.write(0, buildStream(spec));
        dec.finish();
        return { dec, frames };
      }
      const A = make(JA, specA), B = make(JB, specB);
      let aDone = false, bDone = false, guard = 0;
      while ((!aDone || !bDone) && guard++ < 30) {
        if (!aDone) aDone = A.dec.decode() === false;
        if (!bDone) bDone = B.dec.decode() === false;
      }
      check(A.frames.length === 2 && B.frames.length === 2, 'both instances deliver 2 frames');
      for (let i = 0; i < 2; i++) {
        checkExactFrames(check, [A.frames[i]], [oraA.display[i]], 'instance-A frame ' + i);
        checkExactFrames(check, [B.frames[i]], [oraB.display[i]], 'instance-B frame ' + i);
      }
      check(guard < 30, 'interleaving loop terminates');
    }
  },
  {
    group: 'compatibility',
    name: 'no renderer connected: same advancement, one callback per frame, time rule holds',
    run(check) {
      const J = loadJSMpeg();
      const data = readFixture('bframes.m1v');
      let callbacks = 0;
      const dec = new J.Decoder.MPEG1Video({
        decodeFirstFrame: false, decodeBFrames: true,
        onVideoDecode() { callbacks++; }
      });
      // Intentionally do not call connect().
      dec.write(0, data);
      dec.finish();
      let n = 0;
      while (dec.decode()) {
        n++;
        check(Math.abs(dec.currentTime - n / 25) < 1e-9, 'no-renderer time after ' + n);
      }
      check(n === 12, '12 successful decodes without renderer');
      check(callbacks === 12, '12 callbacks without renderer');
      check(dec.decode() === false, 'post-exhaustion decode false');
      check(callbacks === 12, 'no extra callback after exhaustion');
    }
  },
  {
    group: 'compatibility',
    name: 'finish() only marks EOF: delayed reference drains once; repeat finish/decode idempotent; write after finish throws',
    run(check) {
      // Synthetic I0/P2/B1 with a nonzero PTS origin; finish after the first
      // delivery, then the queued B and the delayed P reference drain.
      const ora = oracleDecode(SPEC_DRAIN);
      const J = loadJSMpeg();
      const data = buildStream(SPEC_DRAIN);
      const frames = [];
      const cbTimes = [];
      const dec = new J.Decoder.MPEG1Video({
        decodeFirstFrame: false, decodeBFrames: true,
        onVideoDecode(d) { cbTimes.push(d.currentTime); }
      });
      dec.connect({ resize() {}, render(y, cr, cb) { frames.push({ y: Uint8Array.from(y), cr: Uint8Array.from(cr), cb: Uint8Array.from(cb) }); } });
      dec.write(1.5, data);
      check(dec.decode() === true, 'first decode delivers I0 before finish');
      check(Math.abs(dec.currentTime - (1.5 + 1 / 25)) < 1e-9, 'PTS origin + 1/25');
      dec.finish();
      check(dec.decode() === true, 'after finish: B1 delivered');
      check(dec.decode() === true, 'after finish: last delayed reference P2 delivered once');
      check(dec.decode() === false, 'drained: decode false');
      const frozenTime = dec.currentTime;
      dec.finish();
      dec.finish();
      check(dec.decode() === false && dec.decode() === false, 'repeat finish/decode do not republish');
      check(dec.currentTime === frozenTime, 'time frozen after drain');
      check(cbTimes.length === 3, 'exactly three callbacks');
      checkExactFrames(check, frames, ora.display, 'drain-order');
      check(Math.abs(cbTimes[2] - (1.5 + 3 / 25)) < 1e-9, 'last callback time uses PTS origin + 3/25');
      let threw = false;
      try { dec.write(0, data); } catch (e) { threw = /finish/.test(e.message); }
      check(threw, 'write() after finish() throws an explicit error');

      // Fixed-material usage pattern: finish immediately after the single write.
      const J2 = loadJSMpeg();
      const dec2 = new J2.Decoder.MPEG1Video({ decodeFirstFrame: false, decodeBFrames: true });
      let rendered = 0;
      dec2.connect({ resize() {}, render() { rendered++; } });
      dec2.write(0, readFixture('bframes.m1v'));
      dec2.finish();
      let n = 0;
      while (dec2.decode()) n++;
      check(n === 12 && rendered === 12, 'fixture: finish-before-loop still delivers all 12');
      for (let i = 0; i < 3; i++) { dec2.finish(); check(dec2.decode() === false, 'repeat finish+decode #' + i + ' stays false'); }
      check(rendered === 12, 'no duplicate renders after repeated finish');
    }
  },
  {
    group: 'compatibility',
    name: 'working memory is at most three complete Y/Cr/Cb plane sets plus block workspace',
    run(check) {
      const J = loadJSMpeg();
      const dec = new J.Decoder.MPEG1Video({ decodeFirstFrame: false, decodeBFrames: true });
      dec.connect({ resize() {}, render() {} });
      dec.write(0, readFixture('bframes.m1v')); // sequence header allocates planes (48x32)
      check(Array.isArray(dec.planeSets) && dec.planeSets.length === 3, 'B mode has exactly 3 plane sets');
      const buffers = new Set();
      for (const s of dec.planeSets) {
        check(s.y.length === 1536, 'Y plane 48*32=1536');
        check(s.cr.length === 384 && s.cb.length === 384, 'chroma planes 24*16=384');
        check(s.y32.buffer === s.y.buffer && s.cr32.buffer === s.cr.buffer && s.cb32.buffer === s.cb.buffer,
          '32-bit views alias their planes');
        buffers.add(s.y.buffer); buffers.add(s.cr.buffer); buffers.add(s.cb.buffer);
      }
      check(buffers.size === 9, 'nine distinct plane ArrayBuffers (3 sets x 3 planes)');
      check(dec.blockData instanceof Int32Array && dec.blockData.length === 64, 'original 64-entry block workspace retained');
      // A B decode must not allocate a fourth set.
      dec.finish();
      let n = 0; while (dec.decode()) n++;
      check(n === 12 && dec.planeSets.length === 3, 'decoding all frames keeps three sets');
    }
  }
];

module.exports = cases;
