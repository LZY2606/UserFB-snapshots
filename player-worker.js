/* -*- mode: javascript; tab-width: 2; indent-tabs-mode: nil; -*-
*
* Copyright (c) 2011-2013 Marcus Geelnard
*
* This file is part of SoundBox.
*
* SoundBox is free software: you can redistribute it and/or modify
* it under the terms of the GNU General Public License as published by
* the Free Software Foundation, either version 3 of the License, or
* (at your option) any later version.
*
* SoundBox is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
* GNU General Public License for more details.
*
* You should have received a copy of the GNU General Public License
* along with SoundBox.  If not, see <http://www.gnu.org/licenses/>.
*
*/

"use strict";

var CPlayerWorker = function() {

  //----------------------------------------------------------------------------
  // Private methods
  //----------------------------------------------------------------------------

  // Oscillators
  var osc_sin = function (value) {
    return Math.sin(value * 6.283184);
  };

  var osc_saw = function (value) {
    return 2 * (value % 1) - 1;
  };

  var osc_square = function (value) {
    return (value % 1) < 0.5 ? 1 : -1;
  };

  var osc_tri = function (value) {
    var v2 = (value % 1) * 4;
    if(v2 < 2) return v2 - 1;
    return 3 - v2;
  };

  var getnotefreq = function (n) {
    // 174.61.. / 44100 = 0.003959503758 (F)
    return 0.003959503758 * Math.pow(2, (n-128)/12);
  };

  // Deterministic PRNG (mulberry32). Replaces Math.random() for noise when a
  // seed is supplied, so a seeded selection export matches a seeded full-song
  // export sample for sample. Each channel gets its own derived stream.
  var makeRng = function (seed) {
    var s = seed >>> 0;
    return function () {
      s = (s + 0x6D2B79F5) >>> 0;
      var t = s;
      t = Math.imul(t ^ (t >>> 15), t | 1);
      t ^= t + Math.imul(t ^ (t >>> 7), t | 61);
      return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
    };
  };

  var createNote = function (instr, n, rowLen, rng) {
    var osc1 = mOscillators[instr.i[0]],
        o1vol = instr.i[1],
        o1xenv = instr.i[3]/32,
        osc2 = mOscillators[instr.i[4]],
        o2vol = instr.i[5],
        o2xenv = instr.i[8]/32,
        noiseVol = instr.i[9],
        attack = instr.i[10] * instr.i[10] * 4,
        sustain = instr.i[11] * instr.i[11] * 4,
        release = instr.i[12] * instr.i[12] * 4,
        releaseInv = 1 / release,
        expDecay = -instr.i[13]/16,
        arp = instr.i[14],
        arpInterval = rowLen * Math.pow(2, 2 - instr.i[15]);

    var noteBuf = new Int32Array(attack + sustain + release);

    // Re-trig oscillators
    var c1 = 0, c2 = 0;

    // Local variables.
    var j, j2, e, t, rsample, o1t, o2t;

    // Generate one note (attack + sustain + release)
    for (j = 0, j2 = 0; j < attack + sustain + release; j++, j2++) {
      if (j2 >= 0) {
        // Switch arpeggio note.
        arp = (arp >> 8) | ((arp & 255) << 4);
        j2 -= arpInterval;

        // Calculate note frequencies for the oscillators
        o1t = getnotefreq(n + (arp & 15) + instr.i[2] - 128);
        o2t = getnotefreq(n + (arp & 15) + instr.i[6] - 128) * (1 + 0.0008 * instr.i[7]);
      }

      // Envelope
      e = 1;
      if (j < attack) {
        e = j / attack;
      } else if (j >= attack + sustain) {
        e = (j - attack - sustain) * releaseInv;
        e = (1 - e) * Math.pow(3, expDecay * e);
      }

      // Oscillator 1
      c1 += o1t * Math.pow(e,o1xenv);
      rsample = osc1(c1) * o1vol;

      // Oscillator 2
      c2 += o2t * Math.pow(e,o2xenv);
      rsample += osc2(c2) * o2vol;

      // Noise oscillator
      if (noiseVol) {
        rsample += (2 * rng() - 1) * noiseVol;
      }

      // Add to (mono) channel buffer
      noteBuf[j] = (80 * rsample * e) | 0;
    }

    return noteBuf;
  };


  //--------------------------------------------------------------------------
  // Private members
  //--------------------------------------------------------------------------

  // Array of oscillator functions
  var mOscillators = [
    osc_sin,
    osc_square,
    osc_saw,
    osc_tri
  ];


  //----------------------------------------------------------------------------
  // Public methods
  //----------------------------------------------------------------------------

  // Initialize buffers etc.
  this.init = function (song, opts) {
    // Prepare song info
    this.song = song;
    var totalSamples = song.rowLen * song.patternLen * (song.endPattern + 1);
    this.totalSamples = totalSamples;

    // Default selection: the whole song, all tracks (legacy behavior).
    this.firstRow = 0;
    this.lastRow = song.endPattern;
    this.firstCol = 0;
    this.lastCol = song.numChannels - 1;
    this.sampleStart = 0;
    this.sampleEnd = totalSamples;
    this.rngSeed = null;

    if (opts) {
      // Legacy row/column selection. The track range still uses the original
      // firstCol/lastCol mechanism, including for sample-range exports.
      if (opts.firstRow !== undefined) this.firstRow = opts.firstRow;
      if (opts.lastRow !== undefined) this.lastRow = opts.lastRow;
      if (opts.firstCol !== undefined) this.firstCol = opts.firstCol;
      if (opts.lastCol !== undefined) this.lastCol = opts.lastCol;

      // Optional sample-accurate export window, given as stereo frames,
      // half-open: [sampleRange[0], sampleRange[1]). It is not constrained to
      // pattern or row boundaries. The song is always replayed from the
      // beginning so note tails, filter state and the cross delay carry over
      // into the window exactly as in a full render.
      if (opts.sampleRange) {
        var rangeStart = opts.sampleRange[0] | 0;
        var rangeEnd = opts.sampleRange[1] | 0;
        if (!(rangeStart >= 0 && rangeEnd > rangeStart &&
              rangeEnd <= totalSamples)) {
          throw new RangeError("sampleRange must be a half-open interval " +
                               "within [0, " + totalSamples + ")");
        }
        this.firstRow = 0;
        this.lastRow = song.endPattern;
        this.sampleStart = rangeStart;
        this.sampleEnd = rangeEnd;
      }

      // Optional noise seed. When omitted, noise uses Math.random() exactly
      // like older versions.
      if (opts.seed !== undefined && opts.seed !== null) {
        this.rngSeed = opts.seed | 0;
      }
    }

    // Only the exported window is allocated as dense PCM. In legacy mode the
    // window covers every rendered row, as before.
    var selectMode = this.sampleStart > 0 || this.sampleEnd < totalSamples;
    this.selectMode = selectMode;
    if (selectMode) {
      this.numSamples = this.sampleEnd - this.sampleStart;
    } else {
      this.numSamples = song.rowLen * song.patternLen *
                        (this.lastRow - this.firstRow + 1);
    }
    this.numWords = this.numSamples * 2;

    // Work on a private snapshot of the song data. Effect commands mutate
    // instrument parameters while rendering; replaying them against the
    // snapshot keeps the caller's song object intact and makes repeated
    // exports of the same song object identical.
    this.songView = {
      rowLen: song.rowLen,
      patternLen: song.patternLen,
      endPattern: song.endPattern,
      numChannels: song.numChannels,
      songData: song.songData.map(function (data) {
        return {
          i: data.i.slice(),
          p: data.p.slice(),
          c: data.c
        };
      })
    };

    // Create work buffers (initially cleared)
    this.mixBufWork = new Int32Array(this.numWords);
  };

  // Generate audio data for a single track
  this.generate = function () {
    // Local variables
    var j, w, p, row, col, currentCol, n, cp,
        k, t, rsample, rowStartSample, f;

    var song = this.songView,
        rowLen = song.rowLen,
        patternLen = song.patternLen,
        selectMode = this.selectMode,
        outStart = this.sampleStart,
        outEnd = this.sampleEnd,
        baseWord = outStart * 2,
        outEndWord = outEnd * 2,
        mixBuf = this.mixBufWork;

    for (currentCol = this.firstCol; currentCol <= this.lastCol; currentCol++) {
      var instr = song.songData[currentCol];

      // Dense stereo buffer for the exported window. The prefix before the
      // window lives in a sparse map that only holds active notes plus the
      // effect/delay history still reachable from the window, so jumping to
      // the second half of a song never allocates PCM for the whole prefix.
      var chnBuf = new Int32Array(this.numWords);
      var hist = selectMode ? new Map() : null;

      // Sparse/dense accessors for absolute stereo word indices.
      var getWord = function (wk) {
        if (wk >= baseWord) {
          return chnBuf[wk - baseWord];
        }
        var v = hist.get(wk);
        return v === undefined ? 0 : v;
      };
      var setWord = function (wk, v) {
        if (wk >= baseWord) {
          chnBuf[wk - baseWord] = v;
        } else if (v) {
          hist.set(wk, v);
        } else {
          hist.delete(wk);
        }
      };
      var addWord = function (wk, v) {
        if (wk >= baseWord) {
          chnBuf[wk - baseWord] += v;
        } else {
          // Match Int32Array wrapping semantics for the sparse prefix store.
          var cur = hist.get(wk);
          hist.set(wk, ((cur === undefined ? 0 : cur) + v) | 0);
        }
      };

      // Largest delay (in stereo words) that any row of this channel can
      // reach. Effect commands can change the delay parameter mid-song, so
      // this has to consider every row rather than only rows seen so far.
      var maxDly = 0;
      if (selectMode) {
        var i28 = instr.i[28];
        for (var p2 = this.firstRow; p2 <= this.lastRow; ++p2) {
          var cp2 = instr.p[p2];
          for (var row2 = 0; row2 < patternLen; ++row2) {
            if (cp2 && instr.c[cp2 - 1].f[row2] === 29) {
              i28 = instr.c[cp2 - 1].f[row2 + patternLen] || 0;
            }
            var d2 = (i28 * rowLen) & ~1;
            if (d2 > maxDly) maxDly = d2;
          }
        }
      }

      // One deterministic noise stream per channel; unseeded renders keep the
      // original Math.random() behavior.
      var rng = this.rngSeed === null ? Math.random :
                makeRng((this.rngSeed >>> 0) + currentCol);

      // Clear effect state
      var low = 0, band = 0, high;
      var lsample, filterActive = false;

      // Clear note cache.
      var noteCache = [];

      // Patterns. In selection mode this always starts at pattern 0 so that
      // effect commands and instrument mutations replay in song order.
      for (p = this.firstRow; p <= this.lastRow; ++p) {
        cp = instr.p[p];

        // Pattern rows
        for (row = 0; row < patternLen; ++row) {
            // Calculate start sample number for this row in the pattern
            rowStartSample = ((p - this.firstRow) * patternLen + row) * rowLen;

            // Rows at or beyond the export window cannot feed any sample in
            // the window (notes and effects only look forward/backward from
            // the current frame), so stop the replay here.
            if (selectMode && rowStartSample >= outEnd) {
              p = this.lastRow;
              row = patternLen;
              break;
            }

            // Execute effect command.
            var cmdNo = cp ? instr.c[cp - 1].f[row] : 0;
            if (cmdNo) {
              instr.i[cmdNo - 1] = instr.c[cp - 1].f[row + patternLen] || 0;

              // Clear the note cache since the instrument has changed.
              if (cmdNo < 17) {
                noteCache = [];
              }
            }

            // Put performance critical instrument properties in local variables
            var oscLFO = mOscillators[instr.i[16]],
                lfoAmt = instr.i[17] / 512,
                lfoFreq = Math.pow(2, instr.i[18] - 9) / rowLen,
                fxLFO = instr.i[19],
                fxFilter = instr.i[20],
                fxFreq = instr.i[21] * 43.23529 * 3.141592 / 44100,
                q = 1 - instr.i[22] / 255,
                dist = instr.i[23] * 1e-5,
                drive = instr.i[24] / 32,
                panAmt = instr.i[25] / 512,
                panFreq = 6.283184 * Math.pow(2, instr.i[26] - 9) / rowLen,
                dlyAmt = instr.i[27] / 255,
                dly = instr.i[28] * rowLen & ~1;  // Must be an even number

            // Generate notes for this pattern row
            for (col = 0; col < 4; ++col) {
              n = cp ? instr.c[cp - 1].n[row + col * patternLen] : 0;
              if (n) {
                if (!noteCache[n]) {
                  noteCache[n] = createNote(instr, n, rowLen, rng);
                }

                // Copy note from the note cache, clipped to the rendered
                // region. Prefix samples go into sparse history, window
                // samples into the dense buffer.
                var noteBuf = noteCache[n];
                var noteStartWord = rowStartSample * 2;
                var toWord = Math.min(noteStartWord + noteBuf.length * 2,
                                      outEndWord);
                for (w = noteStartWord; w < toWord; w += 2) {
                  var noteVal = noteBuf[(w - noteStartWord) >> 1];
                  if (noteVal) {
                    addWord(w, noteVal);
                  }
                }
              }
            }

            // Perform effects for this pattern row, stopping at the end of
            // the export window for a row that straddles the boundary.
            var rowEndWord = Math.min((rowStartSample + rowLen) * 2,
                                      outEndWord);
            for (k = rowStartSample * 2; k < rowEndWord; k += 2) {
              // Dry mono-sample (absolute stereo word index, so LFO/pan phases
              // and the delay line keep their song-absolute position)
              rsample = getWord(k);

              // We only do effects if we have some sound input
              if (rsample || filterActive) {
                // State variable filter
                f = fxFreq;
                if (fxLFO) {
                  f *= oscLFO(lfoFreq * k) * lfoAmt + 0.5;
                }
                f = 1.5 * Math.sin(f);
                low += f * band;
                high = q * (rsample - band) - low;
                band += f * high;
                rsample = fxFilter == 3 ? band : fxFilter == 1 ? high : low;

                // Distortion
                if (dist) {
                  rsample *= dist;
                  rsample = rsample < 1 ? rsample > -1 ? osc_sin(rsample*.25) : -1 : 1;
                  rsample /= dist;
                }

                // Drive
                rsample *= drive;

                // Is the filter active (i.e. still audiable)?
                filterActive = rsample * rsample > 1e-5;

                // Panning
                t = Math.sin(panFreq * k) * panAmt + 0.5;
                lsample = rsample * (1 - t);
                rsample *= t;
              } else {
                lsample = 0;
              }

              // Delay is always done, since it does not need sound input
              if (k >= dly) {
                // Left channel = left + right[-p] * t
                lsample += getWord(k-dly+1) * dlyAmt;

                // Right channel = right + left[-p] * t
                rsample += getWord(k-dly) * dlyAmt;
              }

              // Store in stereo channel buffer (needed for the delay effect)
              setWord(k, lsample | 0);
              setWord(k+1, rsample | 0);

              // ...and add to stereo mix buffer, but only for the exported
              // window (legacy exports cover the whole rendered region).
              if (selectMode) {
                var oi = k - baseWord;
                mixBuf[oi] += lsample | 0;
                mixBuf[oi+1] += rsample | 0;
              } else {
                mixBuf[k] += lsample | 0;
                mixBuf[k+1] += rsample | 0;
              }
            }

            // Prefix words that no future frame's delay line can reach are
            // dead: the next frame reads at most (nextWord - maxDly), where
            // nextWord is the first stereo word of the following row.
            if (selectMode && hist.size) {
              var deadBelow = rowEndWord - maxDly;
              hist.forEach(function (hv, hk) {
                if (hk < deadBelow) hist.delete(hk);
              });
            }
        }

        // Post progress to the main thread...
        var progress = (currentCol - this.firstCol + (p - this.firstRow) /
                        (this.lastRow - this.firstRow + 1)) /
                       (this.lastCol - this.firstCol + 1);
        postMessage({
          cmd: "progress",
          progress: progress,
          buffer: null
        });
      }

      // Once a channel is done its prefix history cannot be needed again.
      if (hist) hist.clear();
    }
  };

  // Get the final buffer (as generated by the generate() method).
  this.getBuf = function () {
    // We no longer need the channel working buffer
    this.chnBufWork = null;

    return this.mixBufWork;
  };
};

var gPlayerWorker = new CPlayerWorker();

onmessage = function (event) {
  if (event.data.cmd === "generate") {
    // Generate the sound data.
    gPlayerWorker.init(event.data.song, event.data.opts);
    gPlayerWorker.generate();

    // Signal that we are done, and send the resulting buffer over to the main
    // thread.
    postMessage({
      cmd: "progress",
      progress: 1,
      buffer: gPlayerWorker.getBuf()
    });
  }
};
