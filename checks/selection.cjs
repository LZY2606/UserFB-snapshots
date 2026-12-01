'use strict';

/*
 * Regression tests for sample-accurate selection exports in player-worker.js.
 *
 * The tests drive the real worker file through node:worker_threads with a
 * small Web Worker shim (Node has no global onmessage/postMessage), so every
 * assertion exercises the actual production message entry point.
 *
 * A selection export must be bit-identical to rendering the same tracks from
 * the start of the song and slicing the half-open stereo-frame window out of
 * that full render: note tails, the state-variable filter, the stereo cross
 * delay, panning and all LFO/modulation phases keep their song-absolute
 * positions.
 */

const fs = require('node:fs');
const path = require('node:path');
const { test } = require('node:test');
const { Worker } = require('node:worker_threads');

const WORKER_PATH = path.resolve(__dirname, '..', 'player-worker.js');

// Minimal Web Worker surface for the browser-style player-worker source.
const WORKER_PRELUDE = `
  const { parentPort } = require('node:worker_threads');
  globalThis.postMessage = function (message) { parentPort.postMessage(message); };
  Object.defineProperty(globalThis, 'onmessage', {
    configurable: true,
    set: function (fn) {
      parentPort.on('message', function (data) { fn({ data: data }); });
    }
  });
`;

// Same shim plus an Int32Array allocation probe, used to verify that jumping
// deep into a song never allocates dense PCM for the whole prefix.
const INTROSPECT_PRELUDE = WORKER_PRELUDE + `
  globalThis.__allocSizes = [];
  const __NativeInt32Array = Int32Array;
  globalThis.Int32Array = class extends __NativeInt32Array {
    constructor(...args) {
      super(...args);
      globalThis.__allocSizes.push(this.length);
    }
  };
  parentPort.on('message', function (data) {
    if (data && data.__introspect) {
      parentPort.postMessage({
        __introspect: true,
        numWords: globalThis.gPlayerWorker.numWords,
        allocSizes: globalThis.__allocSizes.slice()
      });
    }
  });
`;

function workerSource(prelude) {
  return prelude + '\n' + fs.readFileSync(WORKER_PATH, 'utf8');
}

// Send one real "generate" message and resolve with the final Int32Array
// content (copied out before the worker is terminated).
function render(message, prelude) {
  return new Promise((resolve, reject) => {
    const worker = new Worker(workerSource(prelude || WORKER_PRELUDE), { eval: true });
    worker.on('error', reject);
    worker.on('message', msg => {
      if (msg.buffer) {
        const words = Array.from(msg.buffer);
        worker.terminate().then(() => resolve(words));
      }
    });
    worker.postMessage(message);
  });
}

// Render and additionally collect Int32Array allocation metadata.
function renderWithAllocations(message) {
  return new Promise((resolve, reject) => {
    const worker = new Worker(workerSource(INTROSPECT_PRELUDE), { eval: true });
    worker.on('error', reject);
    worker.on('message', msg => {
      if (msg.buffer) {
        const words = Array.from(msg.buffer);
        worker.on('message', info => {
          if (info.__introspect) {
            worker.terminate().then(() => resolve({ words, info }));
          }
        });
        worker.postMessage({ __introspect: true });
      }
    });
    worker.postMessage(message);
  });
}

function expectRejection(message) {
  return render(message).then(
    () => null,
    err => err
  );
}

function arraysEqual(a, b) {
  return a.length === b.length && a.every((v, idx) => v === b[idx]);
}

function cloneSong(song) {
  return {
    rowLen: song.rowLen,
    patternLen: song.patternLen,
    endPattern: song.endPattern,
    numChannels: song.numChannels,
    songData: song.songData.map(data => ({
      i: data.i.slice(),
      p: data.p.slice(),
      c: data.c.map(pat => ({ n: pat.n.slice(), f: pat.f.slice() }))
    }))
  };
}

// Tonal instrument: long release (256 frames) so note tails ring across the
// following pattern, plus an active stereo cross delay and auto-pan.
function tonalInstrument(over) {
  const i = Array(29).fill(0);
  Object.assign(i, {
    0: 0, 1: 180, 2: 128, 4: 0, 5: 0,
    9: 0, 10: 1, 11: 2, 12: 8, 13: 0,
    16: 0, 17: 0, 18: 0, 19: 0,
    20: 0, 21: 100, 22: 200, 23: 0, 24: 32,
    25: 128, 26: 3, 27: 120, 28: 2
  }, over || {});
  return i;
}

// 4 patterns of 4 rows * 32 frames = 512 stereo frames. Pattern 0 holds one
// long note; patterns 1..3 are empty (silent), so any sound found there can
// only come from note tails, the filter or the cross delay.
function makeSong() {
  return {
    rowLen: 32,
    patternLen: 4,
    endPattern: 3,
    numChannels: 1,
    songData: [{
      i: tonalInstrument(),
      p: [1, 0, 0, 0],
      c: [{
        n: [140, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0],
        f: [0, 0, 0, 0, 0, 0, 0, 0]
      }]
    }]
  };
}

function makeNoiseSong() {
  const song = makeSong();
  song.songData[0].i = tonalInstrument({ 9: 200, 12: 6 });
  return song;
}

function makeTwoChannelSong() {
  const song = makeSong();
  song.numChannels = 2;
  song.songData.push({
    i: tonalInstrument({ 1: 120, 25: 200, 26: 5, 28: 3 }),
    p: [1, 0, 0, 0],
    c: [{
      n: [0, 0, 0, 0, 152, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0],
      f: [0, 0, 0, 0, 0, 0, 0, 0]
    }]
  });
  return song;
}

const TOTAL_FRAMES = 512;
const SEED = 20260704;

async function run(check) {
  await test('legacy messages keep rendering by the old row/column rules', async () => {
    const legacyFull = await render({ cmd: 'generate', song: cloneSong(makeSong()) });
    check(Array.isArray(legacyFull) && legacyFull.length === TOTAL_FRAMES * 2,
      'legacy full export covers every stereo frame as interleaved words');
    check(legacyFull.some(v => v !== 0), 'legacy full export contains audio');

    const legacyRows = await render({
      cmd: 'generate',
      song: cloneSong(makeSong()),
      opts: { firstRow: 1, lastRow: 2, firstCol: 0, lastCol: 0 }
    });
    check(legacyRows.length === 2 * makeSong().patternLen * 32 * 2,
      'legacy row selection keeps its original output size');
  });

  await test('sampleRange is half-open and returns exactly the window as interleaved stereo Int32 words', async () => {
    const start = 145, end = 299; // deliberately unaligned to any row/pattern boundary
    const selection = await render({
      cmd: 'generate',
      song: cloneSong(makeSong()),
      opts: { seed: SEED, sampleRange: [start, end] }
    });
    check(selection.length === (end - start) * 2,
      'output word count is exactly twice the half-open frame interval length');

    const full = await render({
      cmd: 'generate',
      song: cloneSong(makeSong()),
      opts: { seed: SEED }
    });
    check(full.length === TOTAL_FRAMES * 2, 'reference render spans the whole song');

    let stereoPairFound = false;
    for (let f = 0; f < end - start; f++) {
      if (selection[2 * f] !== selection[2 * f + 1]) {
        stereoPairFound = true;
        break;
      }
    }
    check(stereoPairFound, 'adjacent words form distinct left/right stereo samples');

    const single = await render({
      cmd: 'generate',
      song: cloneSong(makeSong()),
      opts: { seed: SEED, sampleRange: [200, 201] }
    });
    check(single.length === 2, 'the smallest possible cut is one stereo frame (two words)');
    check(single[0] === full[400] && single[1] === full[401],
      'a single-frame cut equals the same frame in the full render');
  });

  await test('selection exports match a full render sliced to the same window', async () => {
    const full = await render({
      cmd: 'generate',
      song: cloneSong(makeSong()),
      opts: { seed: SEED }
    });
    const ranges = [
      [0, 256],
      [145, 299],
      [200, 201],
      [300, TOTAL_FRAMES]
    ];
    for (const [start, end] of ranges) {
      const selection = await render({
        cmd: 'generate',
        song: cloneSong(makeSong()),
        opts: { seed: SEED, sampleRange: [start, end] }
      });
      check(arraysEqual(selection, full.slice(start * 2, end * 2)),
        'selection [' + start + ',' + end + ') is bit-identical to the sliced full render');
    }
  });

  await test('a cut starting inside a silent pattern inherits note tails and the cross delay', async () => {
    // Pattern 1 starts at frame 128 and contains no notes. The pattern-0 note
    // releases until frame 276; the 32-frame cross delay keeps echoing it
    // until frame 308.
    const start = 144, end = 300;
    const selection = await render({
      cmd: 'generate',
      song: cloneSong(makeSong()),
      opts: { seed: SEED, sampleRange: [start, end] }
    });
    const full = await render({
      cmd: 'generate',
      song: cloneSong(makeSong()),
      opts: { seed: SEED }
    });

    check(arraysEqual(selection, full.slice(start * 2, end * 2)),
      'silent-pattern selection matches the full render including carried-over state');
    check(selection.slice(0, 32).some(v => v !== 0),
      'the first rows of the silent pattern carry the still-ringing note tail');

    // The dry note envelope ends at frame 276 (4 attack + 16 sustain +
    // 256 release). Sound in frames 278..300 can only come from carried
    // effect state: the stereo cross delay and/or the ringing filter.
    const effectOnly = full.slice(278 * 2, 300 * 2);
    check(effectOnly.some(v => v !== 0),
      'cross-delay echoes and filter ring from the previous pattern survive into the selection');
  });

  await test('track range selection follows the original firstCol/lastCol mechanism', async () => {
    const song = makeTwoChannelSong();
    const fullTrackOne = await render({
      cmd: 'generate',
      song: cloneSong(song),
      opts: { seed: SEED, firstCol: 1, lastCol: 1 }
    });
    const selectionTrackOne = await render({
      cmd: 'generate',
      song: cloneSong(song),
      opts: { seed: SEED, firstCol: 1, lastCol: 1, sampleRange: [144, 400] }
    });
    check(arraysEqual(selectionTrackOne, fullTrackOne.slice(288, 800)),
      'sampleRange combined with a track range equals the sliced same-track full render');
  });

  await test('seeded noise selections match seeded full-song exports', async () => {
    const song = makeNoiseSong();
    const seededFullA = await render({
      cmd: 'generate',
      song: cloneSong(song),
      opts: { seed: 777 }
    });
    const seededFullB = await render({
      cmd: 'generate',
      song: cloneSong(song),
      opts: { seed: 777 }
    });
    check(arraysEqual(seededFullA, seededFullB),
      'the same noise seed reproduces the identical full render');

    const seededSelection = await render({
      cmd: 'generate',
      song: cloneSong(song),
      opts: { seed: 777, sampleRange: [144, 300] }
    });
    check(arraysEqual(seededSelection, seededFullA.slice(288, 600)),
      'a seeded noise selection equals the same-seed full render slice');

    const unseededA = await render({
      cmd: 'generate',
      song: cloneSong(song),
      opts: {}
    });
    const unseededB = await render({
      cmd: 'generate',
      song: cloneSong(song),
      opts: {}
    });
    check(!arraysEqual(unseededA, unseededB),
      'messages without a seed still use random noise (legacy behavior)');
  });

  await test('repeated exports of one song object do not pollute each other', async () => {
    const sharedSong = makeSong();
    const snapshot = JSON.stringify(sharedSong);

    const firstFull = await render({
      cmd: 'generate',
      song: sharedSong,
      opts: { seed: 9 }
    });
    await render({
      cmd: 'generate',
      song: sharedSong,
      opts: { seed: 9, sampleRange: [144, 300] }
    });
    const secondFull = await render({
      cmd: 'generate',
      song: sharedSong,
      opts: { seed: 9 }
    });

    check(arraysEqual(firstFull, secondFull),
      'a full render after a selection render on the same object is unchanged');
    check(JSON.stringify(sharedSong) === snapshot,
      'effect-command parameter changes never mutate the caller song object');
  });

  await test('invalid sample ranges are rejected', async () => {
    const empty = await expectRejection({
      cmd: 'generate',
      song: cloneSong(makeSong()),
      opts: { sampleRange: [100, 100] }
    });
    check(empty instanceof Error, 'an empty (zero-frame) interval is rejected');

    const outOfBounds = await expectRejection({
      cmd: 'generate',
      song: cloneSong(makeSong()),
      opts: { sampleRange: [0, TOTAL_FRAMES + 1] }
    });
    check(outOfBounds instanceof Error, 'an interval past the song end is rejected');
  });

  await test('jumping to the second half allocates no PCM for the whole prefix', async () => {
    const big = makeSong();
    big.endPattern = 49; // 50 patterns, 6400 stereo frames total
    big.songData[0].p = new Array(50).fill(0);
    big.songData[0].p[0] = 1;
    const bigTotal = big.rowLen * big.patternLen * (big.endPattern + 1);

    const { words, info } = await renderWithAllocations({
      cmd: 'generate',
      song: cloneSong(big),
      opts: { seed: 1, sampleRange: [bigTotal - 64, bigTotal] }
    });
    const full = await render({
      cmd: 'generate',
      song: cloneSong(big),
      opts: { seed: 1 }
    });

    check(words.length === 128, 'the deep selection returns only the requested 64 frames');
    check(arraysEqual(words, full.slice((bigTotal - 64) * 2)),
      'the deep selection still matches the full render slice');
    check(info.numWords === 128,
      'the dense work buffer is sized to the selection, not the song');
    check(info.allocSizes.every(size => size <= 300),
      'every allocation stays at note/selection scale (largest is the 276-word note buffer), never full-prefix PCM');
  });
}

module.exports = { run };
