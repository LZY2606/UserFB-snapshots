'use strict';
/*
 * examples/bframes.cjs
 *
 * End-to-end demo for JSMpeg.Decoder.MPEG1Video with decodeBFrames:true.
 * Loads the real src/ implementation through task_support/load.cjs (no npm
 * packages, no browser, no external decoder), decodes the attached
 * fixtures/bframes.m1v (48x32, 25fps, decode order
 * I0/P3/B1/B2/P6/B4/B5/P9/B7/B8/P11/B10) and checks the 12 display-order
 * frames and their timestamps against fixtures/bframes.yuv, which is an
 * independently decoded Y/Cb/Cr reference in display order.
 *
 * Run: node examples/bframes.cjs   (from the repository root)
 * On success the last line is exactly: BFRAMES_DEMO_OK
 */

const fs = require('node:fs');
const path = require('node:path');
const assert = require('node:assert/strict');
const loadJSMpeg = require('../task_support/load.cjs');

const ROOT = path.join(__dirname, '..');
const WIDTH = 48;
const HEIGHT = 32;
const FRAME_BYTES = WIDTH * HEIGHT * 3 / 2; // 2304 = Y 1536 + Cb 384 + Cr 384
const FRAME_RATE = 25;
const EXPECTED_FRAMES = 12;
const MAX_ERROR_LIMIT = 4;
const MEAN_ERROR_LIMIT = 1;

function main() {
  const JSMpeg = loadJSMpeg();
  const stream = fs.readFileSync(path.join(ROOT, 'fixtures', 'bframes.m1v'));
  const reference = fs.readFileSync(path.join(ROOT, 'fixtures', 'bframes.yuv'));
  assert.equal(reference.length, EXPECTED_FRAMES * FRAME_BYTES, 'reference YUV size');

  const frames = [];
  let callbacks = 0;
  const callbackTimes = [];

  const decoder = new JSMpeg.Decoder.MPEG1Video({
    decodeFirstFrame: false,
    decodeBFrames: true,
    onVideoDecode(dec, elapsed) {
      callbacks++;
      callbackTimes.push(dec.currentTime);
      if (typeof elapsed !== 'number') throw new Error('decode callback elapsed argument missing');
    }
  });

  decoder.connect({
    resize(width, height) {
      assert.equal(width, WIDTH, 'resize width');
      assert.equal(height, HEIGHT, 'resize height');
      console.log(`resize: ${width}x${height}`);
    },
    // JSMpeg renderer convention is render(y, cr, cb); the reference file is
    // Y/Cb/Cr, so the callback's third argument is Cb and second is Cr.
    render(y, cr, cb) {
      assert.equal(y.length, WIDTH * HEIGHT, 'Y plane size');
      assert.equal(cr.length, (WIDTH >> 1) * (HEIGHT >> 1), 'Cr plane size');
      assert.equal(cb.length, (WIDTH >> 1) * (HEIGHT >> 1), 'Cb plane size');
      frames.push({ y: Uint8Array.from(y), cb: Uint8Array.from(cb), cr: Uint8Array.from(cr) });
    }
  });

  // The whole material is handed over in one write(); finish() only marks EOF.
  decoder.write(0, stream);
  decoder.finish();

  let successful = 0;
  while (decoder.decode()) {
    successful++;
    assert.ok(successful <= EXPECTED_FRAMES, 'no more than 12 deliveries');
    assert.equal(frames.length, successful, 'one render per successful decode');
    assert.equal(callbacks, successful, 'one callback per successful decode');
    const expectedTime = successful / FRAME_RATE; // first PTS is the origin (0)
    assert.ok(Math.abs(decoder.currentTime - expectedTime) < 1e-9,
      `currentTime after frame ${successful}: ${decoder.currentTime} !== ${expectedTime}`);
  }

  assert.equal(successful, EXPECTED_FRAMES, '12 successful decode() calls');
  assert.equal(frames.length, EXPECTED_FRAMES, '12 rendered frames');
  assert.equal(callbacks, EXPECTED_FRAMES, '12 onVideoDecode callbacks');
  assert.equal(decoder.currentTime, EXPECTED_FRAMES / FRAME_RATE, 'final currentTime');

  // Drain idempotency: repeated finish/decode never republish or advance time.
  const frozenTime = decoder.currentTime;
  for (let i = 0; i < 3; i++) {
    decoder.finish();
    assert.equal(decoder.decode(), false, 'post-finish decode #' + i + ' returns false');
  }
  assert.equal(frames.length, EXPECTED_FRAMES, 'no duplicate frames after drain');
  assert.equal(callbacks, EXPECTED_FRAMES, 'no duplicate callbacks after drain');
  assert.equal(decoder.currentTime, frozenTime, 'time frozen after drain');

  // Pixel comparison in display order against the independent reference.
  let globalMax = 0;
  let globalSum = 0;
  let globalCount = 0;
  const perFrame = [];
  frames.forEach((frame, index) => {
    let max = 0, sum = 0, count = 0;
    const planes = [frame.y, frame.cb, frame.cr]; // Y, Cb, Cr order
    let offset = index * FRAME_BYTES;
    for (const plane of planes) {
      for (const value of plane) {
        const error = Math.abs(value - reference[offset++]);
        if (error > max) max = error;
        sum += error;
        count++;
      }
    }
    const mean = sum / count;
    perFrame.push({ index, max, mean, time: callbackTimes[index] });
    if (max > globalMax) globalMax = max;
    globalSum += sum;
    globalCount += count;
  });
  const globalMean = globalSum / globalCount;

  for (const f of perFrame) {
    assert.ok(f.max <= MAX_ERROR_LIMIT, `frame ${f.index} max error ${f.max} > ${MAX_ERROR_LIMIT}`);
    assert.ok(f.mean <= MEAN_ERROR_LIMIT, `frame ${f.index} mean error ${f.mean.toFixed(4)} > ${MEAN_ERROR_LIMIT}`);
    console.log(`display frame ${String(f.index).padStart(2, '0')} t=${f.time.toFixed(2)}s max_err=${f.max} mae=${f.mean.toFixed(3)}`);
  }
  assert.ok(globalMax <= MAX_ERROR_LIMIT, `global max error ${globalMax}`);
  assert.ok(globalMean <= MEAN_ERROR_LIMIT, `global mean error ${globalMean}`);

  console.log(`BFRAMES_DEMO frames=${frames.length} max_error=${globalMax} mean_error=${globalMean.toFixed(4)} frameRate=${FRAME_RATE}`);
  console.log('BFRAMES_DEMO_OK');
}

try {
  main();
} catch (err) {
  console.error('BFRAMES_DEMO_FAILED:', err && err.stack ? err.stack : err);
  process.exit(1);
}
