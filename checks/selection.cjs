'use strict';

// Regression checks for sample-accurate selection exports from the SoundBox
// player worker. The worker is executed in a VM with the same onmessage /
// postMessage surface it has inside a real Web Worker, so every assertion is
// made against the actual messages (and buffers) the production entry point
// produces.

const { test } = require('node:test');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');

const WORKER_SRC = fs.readFileSync(
  path.join(__dirname, '..', 'player-worker.js'), 'utf8');

// ---------------------------------------------------------------------------
// Worker harness
// ---------------------------------------------------------------------------

// Create a fresh player worker instance. Each instance mirrors one real Worker
// (own global state, own message queue). `monitor` records every Int32Array
// length the worker allocates, which lets us verify that a selection export
// does not allocate PCM for the whole prefix of the song.
function createWorker(options) {
  const outbox = [];
  const context = {
    onmessage: null,
    postMessage(message) { outbox.push(message); },
  };

  if (options && options.monitor) {
    const sizes = [];
    const RealInt32Array = Int32Array;
    context.Int32Array = new Proxy(RealInt32Array, {
      construct(target, args) {
        sizes.push(args[0]);
        return new target(...args);
      },
    });
    context.__sizes = sizes;
  }

  vm.createContext(context);
  vm.runInContext(WORKER_SRC, context, { filename: 'player-worker.js' });

  return {
    sizes: context.__sizes,
    // Post a "generate" message exactly like the main thread does and return
    // the final Int32Array buffer from the "progress" message that carries it.
    generate(song, opts) {
      outbox.length = 0;
      context.onmessage({ data: { cmd: 'generate', song, opts } });

      if (outbox.length === 0) {
        throw new Error('worker produced no messages');
      }
      const final = outbox[outbox.length - 1];
      if (final.cmd !== 'progress' || final.progress !== 1) {
        throw new Error('worker did not finish with a completed progress message');
      }
      for (const message of outbox.slice(0, -1)) {
        if (message.cmd !== 'progress' || message.buffer !== null) {
          throw new Error('unexpected intermediate worker message');
        }
      }
      return final.buffer;
    },
  };
}

// ---------------------------------------------------------------------------
// Song builders
// ---------------------------------------------------------------------------

// A full 29-parameter instrument. Overrides keep the songs readable while every
// parameter stays in its valid range for the player.
function instrument(overrides) {
  const i = new Array(29).fill(0);
  Object.assign(i, {
    0: 0, 1: 180, 2: 128, 3: 16,
    4: 2, 5: 80, 6: 128, 7: 6, 8: 16,
    9: 0, 10: 1, 11: 3, 12: 10, 13: 3, 14: 2, 15: 2,
    16: 0, 17: 120, 18: 4, 19: 1, 20: 1, 21: 150, 22: 50,
    23: 40, 24: 32, 25: 300, 26: 3, 27: 210, 28: 2,
  }, overrides || {});
  return i;
}

function pattern(patternLen) {
  return {
    n: new Array(4 * patternLen).fill(0),
    f: new Array(2 * patternLen).fill(0),
  };
}

function singleTrackSong(spec) {
  const patterns = [];
  for (let p = 0; p <= spec.endPattern; p++) {
    const pat = pattern(spec.patternLen);
    if (spec.fill) spec.fill(pat, p);
    patterns.push(pat);
  }
  return {
    rowLen: spec.rowLen,
    patternLen: spec.patternLen,
    endPattern: spec.endPattern,
    numChannels: 1,
    songData: [{
      i: spec.i,
      p: patterns.map((_, k) => k + 1),
      c: patterns,
    }],
  };
}

function multiTrackSong(spec) {
  const songData = [];
  for (let t = 0; t < spec.instruments.length; t++) {
    const patterns = [];
    for (let p = 0; p <= spec.endPattern; p++) {
      const pat = pattern(spec.patternLen);
      if (spec.fills && spec.fills[t]) spec.fills[t](pat, p);
      patterns.push(pat);
    }
    songData.push({
      i: spec.instruments[t],
      p: patterns.map((_, k) => k + 1),
      c: patterns,
    });
  }
  return {
    rowLen: spec.rowLen,
    patternLen: spec.patternLen,
    endPattern: spec.endPattern,
    numChannels: spec.instruments.length,
    songData,
  };
}

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

function songFrames(song) {
  return song.rowLen * song.patternLen * (song.endPattern + 1);
}

function framesOf(buf) {
  return buf.length / 2;
}

function toArray(buf) {
  return Array.from(buf);
}

function sameSamples(a, b) {
  if (a.length !== b.length) return false;
  for (let i = 0; i < a.length; i++) {
    if (a[i] !== b[i]) return false;
  }
  return true;
}

// Extract the interleaved stereo words for frames [start, end) from a buffer.
function frameSlice(buf, start, end) {
  return Array.from(buf.slice(start * 2, end * 2));
}

function anyNonZero(samples) {
  for (let i = 0; i < samples.length; i++) {
    if (samples[i] !== 0) return true;
  }
  return false;
}

function firstDifference(a, b) {
  const n = Math.min(a.length, b.length);
  for (let i = 0; i < n; i++) {
    if (a[i] !== b[i]) return i;
  }
  return a.length === b.length ? -1 : n;
}

function cloneSong(song) {
  return JSON.parse(JSON.stringify(song));
}

// A song with running instruments: noise, arpeggio, LFO filter, distortion,
// panning and a stereo cross delay, plus an effect command that changes an
// instrument parameter mid-song.
function richSong() {
  const patternLen = 4;
  return singleTrackSong({
    rowLen: 24,
    patternLen,
    endPattern: 2,
    i: instrument({ 9: 12 }),
    fill(pat, p) {
      if (p === 0) {
        pat.n[0] = 140;                       // row 0, column 0
        pat.n[2 + patternLen] = 150;          // row 2, column 1
      } else if (p === 1) {
        pat.n[1] = 132;                       // row 1, column 0
        pat.f[0] = 25;                        // row 0: change pan amount
        pat.f[patternLen] = 90;
      } else {
        pat.n[1] = 136;                       // row 1, column 0
      }
    },
  });
}

// ---------------------------------------------------------------------------
// Checks
// ---------------------------------------------------------------------------

async function run(check) {
  // --- Old messages keep their original row/column semantics ---------------
  await test('legacy export keeps row-range semantics', () => {
    const rowLen = 16;
    const patternLen = 2;
    // No panning/LFO modulation and no delay: those depend on the absolute
    // sample position, so a legacy export that starts at a later row would
    // otherwise (correctly) differ from the same slice of a whole-song render.
    const song = singleTrackSong({
      rowLen,
      patternLen,
      endPattern: 2,
      i: instrument({ 9: 0, 17: 0, 19: 0, 25: 0, 27: 0, 28: 0 }),
      fill(pat, p) {
        if (p === 0) pat.n[0] = 140;
        if (p === 2) pat.n[0] = 148;
      },
    });
    const offset = rowLen * patternLen;

    const worker = createWorker();
    const full = worker.generate(song);
    check(full.length === songFrames(song) * 2,
      'whole-song export has one interleaved stereo value pair per frame');
    check(framesOf(full) === songFrames(song),
      'whole-song export frame count equals the song length');

    const firstOnly = worker.generate(song, {
      firstRow: 0, lastRow: 0, firstCol: 0, lastCol: 0,
    });
    check(firstOnly.length === offset * 2,
      'legacy row selection renders exactly its pattern');
    check(sameSamples(toArray(firstOnly), frameSlice(full, 0, offset)),
      'legacy selection of the first pattern matches the whole-song start');

    // Pattern 1 is silent: a legacy render of just that pattern does not
    // replay anything from pattern 0, so it stays silent.
    const silentPattern = worker.generate(song, {
      firstRow: 1, lastRow: 1, firstCol: 0, lastCol: 0,
    });
    check(!anyNonZero(toArray(silentPattern)),
      'legacy render of a silent pattern stays silent (no state replay)');

    // Pattern 2 has a note, so a legacy export of it is audible even though
    // it starts mid-song.
    const thirdPattern = worker.generate(song, {
      firstRow: 2, lastRow: 2, firstCol: 0, lastCol: 0,
    });
    check(thirdPattern.length === offset * 2,
      'legacy export of the last pattern has the expected length');
    check(anyNonZero(toArray(thirdPattern)),
      'legacy export of the last pattern renders its own notes');
  });

  // --- An arbitrary sample range is an exact slice of the full render ------
  await test('selection export is an exact slice of the full render', () => {
    const song = richSong();
    const total = songFrames(song);
    const seed = 2024;
    const worker = createWorker();
    const full = worker.generate(song, { seed });

    const ranges = [
      [0, total],
      [1, total],
      [0, 7],
      [total - 5, total],
      [song.rowLen + 3, 2 * song.rowLen + 11],
      [song.rowLen * song.patternLen * 2 + 5, total - 2],
    ];

    for (const [start, end] of ranges) {
      const selected = worker.generate(song, { seed, startSample: start, endSample: end });
      const tag = '[' + start + ',' + end + ')';
      check(selected.length === (end - start) * 2,
        'selection ' + tag + ' has exactly end-start stereo frames');
      check(sameSamples(toArray(selected), frameSlice(full, start, end)),
        'selection ' + tag + ' equals the matching full-render slice');
    }
  });

  // --- The cut point is a single stereo frame, independent of row bounds ---
  await test('selection cut points are stereo-frame accurate', () => {
    const song = richSong();
    const total = songFrames(song);
    const seed = 77;
    const worker = createWorker();
    const full = worker.generate(song, { seed });

    // Deliberately unaligned to the row length and the pattern length.
    const cuts = [1, 7, song.rowLen - 1, song.rowLen + 5,
                  song.rowLen * song.patternLen + 1];
    for (const start of cuts) {
      const selected = worker.generate(song, {
        seed, startSample: start, endSample: start + 1,
      });
      check(selected.length === 2,
        'one-frame selection at ' + start + ' is a single stereo frame');
      check(sameSamples(toArray(selected), frameSlice(full, start, start + 1)),
        'one-frame selection at ' + start + ' matches the full render word-for-word');
    }
  });

  // --- Selection starting inside a silent pattern, fed by the prior pattern -
  await test('selection in a silent pattern carries notes and cross delay', () => {
    const rowLen = 16;
    const patternLen = 2;
    const instrumentBase = {
      9: 0,          // no noise: content must come from the note tail
      10: 1,         // attack: 4
      11: 3,         // sustain: 36
      12: 6,         // release: 144, so the note outlives its pattern
      27: 210,       // cross-delay amount
      28: 1,         // cross-delay length: 1 row
      25: 300,       // panning
    };
    const song = singleTrackSong({
      rowLen,
      patternLen,
      endPattern: 1,
      i: instrument(instrumentBase),
      fill(pat, p) {
        if (p === 0) pat.n[0] = 140;          // pattern 1 (p === 1) is silent
      },
    });

    // The silent pattern rendered by itself (old row-range rule) is silent.
    const alone = createWorker().generate(song, {
      firstRow: 1, lastRow: 1, firstCol: 0, lastCol: 0,
    });
    check(!anyNonZero(toArray(alone)),
      'silent pattern rendered on its own contains no sound');

    const worker = createWorker();
    const full = worker.generate(song);
    const patternStart = rowLen * patternLen;   // first frame of the silent pattern
    const start = patternStart + 7;             // mid-pattern, not a row boundary
    const end = songFrames(song);               // 16-frame silent pattern end

    check(start > patternStart && start < end && start % rowLen !== 0,
      'the chosen cut point really sits inside the silent pattern');

    const selected = worker.generate(song, { startSample: start, endSample: end });
    check(selected.length === (end - start) * 2,
      'silent-pattern selection has the requested frame count');
    check(sameSamples(toArray(selected), frameSlice(full, start, end)),
      'silent-pattern selection matches the full-render slice');
    check(anyNonZero(toArray(selected)),
      'the silent-pattern selection is audible because of carried state');

    const left = [];
    const right = [];
    for (let i = 0; i < selected.length; i += 2) {
      left.push(selected[i]);
      right.push(selected[i + 1]);
    }
    check(!sameSamples(left, right),
      'left and right differ, showing panning/cross delay were preserved');

    // Turning the delay amount off must change the window, proving the cross
    // delay from the previous pattern reaches into the selection.
    const drySong = cloneSong(song);
    drySong.songData[0].i[27] = 0;
    const dry = createWorker().generate(drySong, { startSample: start, endSample: end });
    check(firstDifference(toArray(selected), toArray(dry)) !== -1,
      'the cross-delay tail from the previous pattern contributes to the window');
  });

  // --- Seeded white noise agrees between selection and full export ---------
  await test('seeded noise matches between selection and full export', () => {
    const patternLen = 3;
    const song = singleTrackSong({
      rowLen: 20,
      patternLen,
      endPattern: 1,
      i: instrument({ 9: 40, 27: 0, 28: 0 }),
      fill(pat, p) {
        pat.n[p === 0 ? 0 : 1] = 140 + p;
      },
    });
    const total = songFrames(song);

    const worker = createWorker();
    const fullA = worker.generate(song, { seed: 7 });
    const fullB = worker.generate(song, { seed: 7 });
    const fullC = worker.generate(song, { seed: 8 });
    check(sameSamples(toArray(fullA), toArray(fullB)),
      'the same song and seed render identically twice');
    check(firstDifference(toArray(fullA), toArray(fullC)) !== -1,
      'a different seed produces different noise');

    const start = 13;
    const end = total - 4;
    const selected = worker.generate(song, { seed: 7, startSample: start, endSample: end });
    check(sameSamples(toArray(selected), frameSlice(fullA, start, end)),
      'seeded selection equals the seeded full render over the same range');

    const plainSelected = worker.generate(song, { startSample: start, endSample: end });
    const plainFull = worker.generate(song);
    check(sameSamples(toArray(plainSelected), frameSlice(plainFull, start, end)),
      'the default seed also makes selection and full export agree');
  });

  // --- Track ranges are inherited from the old selection mechanism ---------
  await test('selection uses the same track range as the old messages', () => {
    const patternLen = 3;
    const song = multiTrackSong({
      rowLen: 20,
      patternLen,
      endPattern: 1,
      instruments: [
        instrument({ 1: 160, 9: 0, 27: 0, 28: 0 }),
        instrument({ 1: 120, 9: 20, 27: 180, 28: 1 }),
        instrument({ 1: 90, 9: 0, 25: 0 }),
      ],
      fills: [
        (pat) => { pat.n[0] = 140; },
        (pat, p) => { pat.n[p === 0 ? 1 : 2] = 152; },
        (pat) => { pat.n[1] = 136; },
      ],
    });
    const total = songFrames(song);
    const start = 11;
    const end = total - 3;

    const worker = createWorker();
    const reference = worker.generate(song, { firstCol: 0, lastCol: 1, seed: 3 });
    const selected = worker.generate(song, {
      firstCol: 0, lastCol: 1, seed: 3, startSample: start, endSample: end,
    });
    check(selected.length === (end - start) * 2,
      'multi-track selection has the requested frame count');
    check(sameSamples(toArray(selected), frameSlice(reference, start, end)),
      'selection over tracks 0..1 matches the same tracks rendered from the start');

    const other = worker.generate(song, {
      firstCol: 2, lastCol: 2, seed: 3, startSample: start, endSample: end,
    });
    check(other.length === (end - start) * 2,
      'selection restricted to one other track keeps the frame count');
    check(firstDifference(toArray(selected), toArray(other)) !== -1,
      'a different track range yields a different selection');
  });

  // --- Consecutive exports of the same song object stay independent --------
  await test('consecutive exports of one song object do not pollute each other', () => {
    const song = richSong();
    const snapshot = cloneSong(song);
    const originalInstrument = song.songData[0].i.slice();
    const seed = 11;
    const total = songFrames(song);

    const refFull = createWorker().generate(cloneSong(song), { seed });
    const refSelA = createWorker().generate(cloneSong(song),
      { seed, startSample: 100, endSample: 220 });
    const refSelB = createWorker().generate(cloneSong(song),
      { seed, startSample: 33, endSample: 77 });

    // One worker, one song object, several exports in a row. The rich song has
    // an effect command that rewrites the pan amount mid-song; if such changes
    // leaked, the later exports would not match the fresh references.
    const worker = createWorker();
    worker.generate(song, { seed, firstRow: 0, lastRow: 0, firstCol: 0, lastCol: 0 });
    const selA = worker.generate(song, { seed, startSample: 100, endSample: 220 });
    check(sameSamples(toArray(selA), toArray(refSelA)),
      'a selection after a legacy export matches a fresh selection');

    const selB = worker.generate(song, { seed, startSample: 33, endSample: 77 });
    check(sameSamples(toArray(selB), toArray(refSelB)),
      'a second selection after the first one matches a fresh selection');

    const full = worker.generate(song, { seed });
    check(full.length === total * 2,
      'the repeated full export still has the whole-song length');
    check(sameSamples(toArray(full), toArray(refFull)),
      'a full export after selections matches a fresh full export');

    check(JSON.stringify(song) === JSON.stringify(snapshot),
      'rendering leaves the song object untouched');
    check(sameSamples(song.songData[0].i, originalInstrument),
      'instrument parameters are not mutated by effect commands during export');
  });

  // --- Memory: no PCM for the whole prefix when jumping into the song ------
  await test('selection allocates only the window, active notes and history', () => {
    const rowLen = 64;
    const patternLen = 4;
    const endPattern = 7;
    const song = singleTrackSong({
      rowLen,
      patternLen,
      endPattern,
      i: instrument({ 9: 0, 27: 0, 28: 0, 10: 1, 11: 1, 12: 10 }),
      fill(pat, p) {
        if (p === endPattern) pat.n[0] = 140;   // note in the last pattern
      },
    });

    const total = songFrames(song);
    const start = total - 148;
    const end = total;
    const prefixWords = start * 2;
    const fullWords = total * 2;

    const reference = createWorker().generate(song, { startSample: start, endSample: end });

    const monitored = createWorker({ monitor: true });
    const selected = monitored.generate(song, { startSample: start, endSample: end });

    check(monitored.sizes.length > 0, 'the selection export allocated buffers');
    check(monitored.sizes[0] === (end - start) * 2,
      'the mix buffer is sized for exactly the selected window');
    check(monitored.sizes.every(size => size < prefixWords),
      'no work buffer is as large as the PCM of the skipped prefix');
    check(monitored.sizes.every(size => size < fullWords),
      'no work buffer is as large as the whole song');
    check(selected.length === (end - start) * 2,
      'the selection near the song end has the requested frame count');
    check(sameSamples(toArray(selected), toArray(reference)),
      'the late selection equals the same range of a whole-song render');
  });
}

module.exports = { run };
