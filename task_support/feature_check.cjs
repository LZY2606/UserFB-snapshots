'use strict';

// Feature checks for the DSP.js spectral editing module.
//
// The exported object follows task_support/README.md:
//   module.exports = { cases: { roundtrip, masking, streaming } }
// Each case receives the harness `check(value, message)` assertion helper.
//
// Signals are generated with the Node standard library only (Float64Array,
// Math).  They are mixtures of two tones plus a few short impulses so that the
// checks cover both narrow-band energy and broad-band transients.

const { FFT, SpectralEditor, SpectralMask, OverlapAdd, periodicHann } = require('../dsp.js');

const SAMPLE_RATE = 48000;

// ---------------------------------------------------------------------------
// Signal helpers
// ---------------------------------------------------------------------------

// Sum of two sinusoids.
function dualTone(length, freqA, freqB, ampA, ampB, sampleRate) {
  const out = new Float64Array(length);
  const sr = sampleRate || SAMPLE_RATE;
  for (let i = 0; i < length; i++) {
    out[i] = ampA * Math.sin(2 * Math.PI * freqA * i / sr) +
             ampB * Math.sin(2 * Math.PI * freqB * i / sr);
  }
  return out;
}

// Scatter short impulses (a 1-sample spike plus a 3-sample triangle) into a copy.
function withPulses(input, positions, amplitude) {
  const out = new Float64Array(input);
  const amp = amplitude === undefined ? 0.9 : amplitude;
  positions.forEach(function (p, idx) {
    const sign = idx % 2 === 0 ? 1 : -1;
    if (p >= 0 && p < out.length) out[p] += sign * amp;
    if (p + 1 < out.length) out[p + 1] += sign * amp * 0.5;
    if (p + 2 < out.length) out[p + 2] += sign * amp * 0.25;
  });
  return out;
}

// Single-bin amplitude at `freq` over [begin, end) via a direct projection.
// The region is long enough that opposite-tone leakage is negligible.
function toneAmplitude(signal, freq, begin, end, sampleRate) {
  const sr = sampleRate || SAMPLE_RATE;
  let re = 0;
  let im = 0;
  for (let i = begin; i < end; i++) {
    const phase = 2 * Math.PI * freq * i / sr;
    re += signal[i] * Math.cos(phase);
    im += signal[i] * Math.sin(phase);
  }
  // DC and Nyquist are real single bins: amplitude is |sum| / n.  All other
  // frequencies have positive/negative bin pairs, so the projection is doubled.
  const scale = (freq === 0 || freq === sr / 2) ? 1 : 2;
  return scale * Math.hypot(re, im) / (end - begin);
}

function maxAbsDifference(a, b) {
  const n = Math.min(a.length, b.length);
  let worst = 0;
  for (let i = 0; i < n; i++) {
    worst = Math.max(worst, Math.abs(a[i] - b[i]));
  }
  return worst;
}

// Concatenate the Float64Array blocks returned by push/flush.
function concatBlocks(blocks) {
  let total = 0;
  blocks.forEach(function (block) { total += block.length; });
  const out = new Float64Array(total);
  let offset = 0;
  blocks.forEach(function (block) {
    out.set(block, offset);
    offset += block.length;
  });
  return out;
}

// Render a whole signal through a fresh editor.
function renderWhole(signal, options) {
  const editor = new SpectralEditor(options);
  return editor.process(signal);
}

// Push `signal` through `editor` in host-chosen blocks, returning all output.
function renderChunked(editor, signal, chunkSizes) {
  const blocks = [];
  let position = 0;
  let index = 0;
  while (position < signal.length) {
    const size = chunkSizes[index % chunkSizes.length];
    const next = Math.min(signal.length, position + size);
    blocks.push(editor.push(signal.subarray(position, next)));
    position = next;
    index++;
  }
  blocks.push(editor.flush());
  return concatBlocks(blocks);
}

// ---------------------------------------------------------------------------
// Case: roundtrip
// ---------------------------------------------------------------------------
// An unmasked editor is an identity transform, including the very first and
// very last source samples, for every legal hop.  This exercises the periodic
// Hann window, the first-window schedule, zero padding and the sum-of-squares
// overlap normalisation.  It also checks the OverlapAdd module in isolation.

function roundtrip(check) {
  const N = 256;
  const length = 5003; // deliberately not a multiple of any hop

  const base = dualTone(length, 700, 3000, 0.45, 0.35);
  const signal = withPulses(base, [0, 1, 777, Math.floor(length / 2), length - 3, length - 1], 0.8);

  const hops = [1, N / 8, N / 4, N / 2];

  hops.forEach(function (hop) {
    const output = renderWhole(signal, { bufferSize: N, hopSize: hop, sampleRate: SAMPLE_RATE });

    check(output.length === signal.length,
      'unmasked length preserved for hop ' + hop + ': ' + output.length + ' vs ' + signal.length);
    check(output instanceof Float64Array, 'editor returns Float64Array for hop ' + hop);

    const worst = maxAbsDifference(output, signal);
    check(worst < 1e-9,
      'unmasked reconstruction exact for hop ' + hop + ' (max abs error ' + worst.toExponential(2) + ')');

    // Explicit first/last boundary checks (the phrase "首尾也能还原").
    check(Math.abs(output[0] - signal[0]) < 1e-9, 'first source sample restored for hop ' + hop);
    check(Math.abs(output[length - 1] - signal[length - 1]) < 1e-9,
      'last source sample restored for hop ' + hop);
  });

  // Very short signals (shorter than one window / exactly one hop / one window).
  [1, 2, 63, 64, 65, 255, 256, 257].forEach(function (size) {
    const shortSignal = new Float64Array(size);
    for (let i = 0; i < size; i++) shortSignal[i] = Math.sin(0.31 * i) + 0.1;
    const output = renderWhole(shortSignal, { bufferSize: 128, hopSize: 32, sampleRate: SAMPLE_RATE });
    check(output.length === size, 'short signal length ' + size + ' preserved');
    check(maxAbsDifference(output, shortSignal) < 1e-9, 'short signal ' + size + ' reconstructed');
  });

  // Irregular host blocks must give the same samples as a single render.
  const reference = renderWhole(signal, { bufferSize: N, hopSize: N / 4, sampleRate: SAMPLE_RATE });
  const chunked = renderChunked(
    new SpectralEditor({ bufferSize: N, hopSize: N / 4, sampleRate: SAMPLE_RATE }),
    signal,
    [1, 7, 64, 3, 500, 17, 1000]
  );
  check(chunked.length === reference.length, 'chunked output length matches whole render');
  check(maxAbsDifference(chunked, reference) < 1e-12,
    'chunked push equals whole render (max abs error ' + maxAbsDifference(chunked, reference).toExponential(2) + ')');

  // OverlapAdd in isolation: feed analysis-windowed frames at the same hop
  // schedule and confirm the normalised stream is the original signal.
  const window = periodicHann(N);
  const ola = new OverlapAdd(N, N / 4, window);
  const olaLength = 1024;
  const olaSource = dualTone(olaLength, 1000, 4000, 0.5, 0.25);
  const firstStart = -64 * Math.floor((N - 1) / 64);
  for (let start = firstStart; start < olaLength; start += N / 4) {
    const frame = new Float64Array(N);
    for (let i = 0; i < N; i++) {
      const sourceIndex = start + i;
      const value = sourceIndex >= 0 && sourceIndex < olaLength ? olaSource[sourceIndex] : 0;
      frame[i] = value * window[i]; // analysis window
    }
    ola.addFrame(start, frame);
  }
  const olaOutput = ola.read(0, olaLength);
  check(maxAbsDifference(olaOutput, olaSource) < 1e-9,
    'OverlapAdd module reconstructs windowed frames exactly');

  // Independent FFT sanity: the editor's periodic Hann pair-sum is constant.
  check(Math.abs(window[0]) < 1e-12 && Math.abs(window[N / 2] - 1) < 1e-12,
    'periodic Hann has zero endpoint and unit midpoint');
  const fft = new FFT(N, SAMPLE_RATE);
  const tone = new Float64Array(N);
  for (let i = 0; i < N; i++) tone[i] = Math.cos(2 * Math.PI * 8 * i / N);
  fft.forward(tone);
  check(Math.abs(fft.spectrum[8] - 1) < 1e-9 && fft.spectrum[7] < 1e-9,
    'FFT forward resolves an integer bin (interface still intact)');
}

// ---------------------------------------------------------------------------
// Case: masking
// ---------------------------------------------------------------------------
// Verify the pure mask evaluation (weights, edges, products), then bake masks
// into PCM: a narrow band is removed at one moment while a simultaneous
// lower-frequency "speech" tone survives, and DC / Nyquist are scaled once.

function masking(check) {
  // ---- pure SpectralMask evaluation -------------------------------------
  const mask = new SpectralMask({
    start: 100,
    end: 110,
    lowFrequency: 1000,
    highFrequency: 2000,
    gain: 0.25,
    timeEdge: 5,
    frequencyEdge: 100
  }, SAMPLE_RATE);

  check(Math.abs(mask.gainAt(105, 1500) - 0.25) < 1e-12,
    'core multiplier equals target gain');
  check(Math.abs(mask.gainAt(95, 1500) - 1) < 1e-12,
    'time weight is 1 outside the time edge');
  check(Math.abs(mask.gainAt(97.5, 1500) - (1 + (0.25 - 1) * 0.5)) < 1e-12,
    'time edge is linear (half edge gives half weight)');
  check(Math.abs(mask.gainAt(105, 950) - (1 + (0.25 - 1) * 0.5)) < 1e-12,
    'frequency edge is linear (half edge gives half weight)');
  check(Math.abs(mask.gainAt(105, 2050) - (1 + (0.25 - 1) * 0.5)) < 1e-12,
    'upper frequency edge is linear (half edge gives half weight)');
  check(Math.abs(mask.gainAt(105, 900) - 1) < 1e-12,
    'frequency weight is 1 outside the frequency edge');
  check(Math.abs(mask.gainAt(105, 2100) - 1) < 1e-12,
    'frequency weight is 1 above the frequency edge');

  // Two masks overlapping at one point multiply.
  const overlapMask = new SpectralMask([
    { start: 0, end: 100, lowFrequency: 0, highFrequency: SAMPLE_RATE / 2, gain: 0.5 },
    { start: 50, end: 150, lowFrequency: 0, highFrequency: SAMPLE_RATE / 2, gain: 0.5 }
  ], SAMPLE_RATE);
  check(Math.abs(overlapMask.gainAt(75, 1000) - 0.25) < 1e-12,
    'two overlapping masks multiply (0.5 * 0.5 = 0.25)');
  check(Math.abs(overlapMask.gainAt(25, 1000) - 0.5) < 1e-12,
    'non-overlapping part keeps a single mask multiplier');

  // ---- baked PCM: narrow hum removal next to speech ---------------------
  const N = 256;
  const hop = 64;
  const length = 8192;
  const speechFreq = 700;
  const humFreq = 3000;
  const coreStart = 3000;
  const coreEnd = 5000;
  const regionStart = 3200; // safely inside the time core
  const regionEnd = 4800;

  const signal = dualTone(length, speechFreq, humFreq, 0.5, 0.5);

  const humEdit = {
    start: coreStart,
    end: coreEnd,
    lowFrequency: 2800,
    highFrequency: 3200,
    gain: 0.02,
    timeEdge: 256,
    frequencyEdge: 150
  };

  const baked = renderWhole(signal, { bufferSize: N, hopSize: hop, sampleRate: SAMPLE_RATE, masks: [humEdit] });

  const humBefore = toneAmplitude(signal, humFreq, regionStart, regionEnd);
  const humAfter = toneAmplitude(baked, humFreq, regionStart, regionEnd);
  const speechBefore = toneAmplitude(signal, speechFreq, regionStart, regionEnd);
  const speechAfter = toneAmplitude(baked, speechFreq, regionStart, regionEnd);

  check(humBefore > 0.45, 'source hum tone present before editing (' + humBefore.toFixed(3) + ')');
  check(humAfter < 0.02 * humBefore,
    'hum tone attenuated to under 2% in the mask core (' + humAfter.toExponential(2) + ')');
  check(Math.abs(speechAfter - speechBefore) < 0.03 * speechBefore,
    'simultaneous speech tone preserved in the mask core (' +
      speechBefore.toFixed(3) + ' -> ' + speechAfter.toFixed(3) + ')');

  // Outside the time core the hum must come back essentially untouched.
  const outsideHum = toneAmplitude(baked, humFreq, 200, 1200);
  check(outsideHum > 0.95 * 0.5,
    'hum tone remains outside the edited moment (' + outsideHum.toFixed(3) + ')');

  // ---- DC and Nyquist are scaled exactly once ---------------------------
  const dcNyquist = new Float64Array(length);
  for (let i = 0; i < length; i++) {
    dcNyquist[i] = 0.4 * (i % 2 === 0 ? 1 : -1) + 0.3; // Nyquist square wave + DC
  }

  const fullBand = {
    start: -1e9,
    end: 1e9,
    lowFrequency: 0,
    highFrequency: SAMPLE_RATE / 2,
    gain: 0.5
  };
  const halved = renderWhole(dcNyquist, { bufferSize: N, hopSize: hop, sampleRate: SAMPLE_RATE, masks: [fullBand] });
  const scaled = new Float64Array(length);
  for (let i = 0; i < length; i++) scaled[i] = 0.5 * dcNyquist[i];
  check(maxAbsDifference(halved, scaled) < 1e-9,
    'DC and Nyquist bins are scaled once, not twice (full-band 0.5 mask)');

  // A mid-band kill must leave the low-frequency content and both Nyquist and
  // DC components untouched.  The probe tone sits at 7.5 kHz.
  const probe = new Float64Array(length);
  for (let i = 0; i < length; i++) {
    probe[i] = 0.3 + 0.35 * (i % 2 === 0 ? 1 : -1) +
               0.3 * Math.sin(2 * Math.PI * 7500 * i / SAMPLE_RATE);
  }
  const killed = renderWhole(probe, {
    bufferSize: N,
    hopSize: hop,
    sampleRate: SAMPLE_RATE,
    masks: [{ start: -1e9, end: 1e9, lowFrequency: 7000, highFrequency: 9000, gain: 0 }]
  });

  const probeBefore = toneAmplitude(probe, 7500, 0, length);
  const probeAfter = toneAmplitude(killed, 7500, 0, length);
  check(probeAfter < 0.01 * probeBefore,
    'mid-band probe tone removed (' + probeAfter.toExponential(2) + ')');

  const dcAfter = toneAmplitude(killed, 0, 0, length);
  const nyquistAfter = toneAmplitude(killed, SAMPLE_RATE / 2, 0, length);
  check(Math.abs(dcAfter - 0.3) < 1e-3,
    'DC preserved through a mid-band mask (' + dcAfter.toFixed(4) + ')');
  check(Math.abs(nyquistAfter - 0.35) < 1e-3,
    'Nyquist preserved through a mid-band mask (' + nyquistAfter.toFixed(4) + ')');

  // Low frequency content is preserved by a high-band mask ("低频保留").
  const lowTone = dualTone(length, 200, 9000, 0.5, 0.5);
  const lowKept = renderWhole(lowTone, {
    bufferSize: N,
    hopSize: hop,
    sampleRate: SAMPLE_RATE,
    masks: [{ start: -1e9, end: 1e9, lowFrequency: 7000, highFrequency: 12000, gain: 0.01 }]
  });
  const lowBefore = toneAmplitude(lowTone, 200, 0, length);
  const lowAfter = toneAmplitude(lowKept, 200, 0, length);
  check(Math.abs(lowAfter - lowBefore) < 0.02 * lowBefore,
    'low-frequency content preserved under a high-band mask (' +
      lowBefore.toFixed(3) + ' -> ' + lowAfter.toFixed(3) + ')');

  // A short transient elsewhere is untouched by a narrow local edit, while a
  // hum burst at the edited moment is removed and a speech tone survives.
  const burst = new Float64Array(length);
  for (let i = 0; i < length; i++) {
    burst[i] = 0.45 * Math.sin(2 * Math.PI * speechFreq * i / SAMPLE_RATE) +
               0.45 * Math.sin(2 * Math.PI * humFreq * i / SAMPLE_RATE);
  }
  const pulseAt = 900;
  burst[pulseAt] += 0.9;
  burst[pulseAt + 1] += 0.45;
  const burstEdit = {
    start: 3000,
    end: 5000,
    lowFrequency: 2800,
    highFrequency: 3200,
    gain: 0.02,
    timeEdge: 200,
    frequencyEdge: 100
  };
  const burstOut = renderWhole(burst, {
    bufferSize: N,
    hopSize: hop,
    sampleRate: SAMPLE_RATE,
    masks: [burstEdit]
  });
  check(Math.abs(burstOut[pulseAt] - burst[pulseAt]) < 1e-9,
    'a short impulse outside the edit is preserved exactly');
  const burstHumAfter = toneAmplitude(burstOut, humFreq, regionStart, regionEnd);
  const burstHumBefore = toneAmplitude(burst, humFreq, regionStart, regionEnd);
  const burstSpeechAfter = toneAmplitude(burstOut, speechFreq, regionStart, regionEnd);
  const burstSpeechBefore = toneAmplitude(burst, speechFreq, regionStart, regionEnd);
  check(burstHumAfter < 0.02 * burstHumBefore, 'hum burst removed while the speech tone persists');
  check(Math.abs(burstSpeechAfter - burstSpeechBefore) < 0.03 * burstSpeechBefore,
    'speech tone under the hum burst is preserved');

  // Multiple masks applied to one render also multiply their multipliers.
  const combined = renderWhole(signal, {
    bufferSize: N,
    hopSize: hop,
    sampleRate: SAMPLE_RATE,
    masks: [
      { start: coreStart, end: coreEnd, lowFrequency: 2800, highFrequency: 3200, gain: 0.5, timeEdge: 256, frequencyEdge: 150 },
      { start: coreStart, end: coreEnd, lowFrequency: 2800, highFrequency: 3200, gain: 0.5, timeEdge: 256, frequencyEdge: 150 }
    ]
  });
  const combinedHum = toneAmplitude(combined, humFreq, regionStart, regionEnd);
  check(combinedHum < 0.26 * humBefore,
    'two identical 0.5 masks combine to ~0.25 (' + combinedHum.toExponential(2) + ')');
}

// ---------------------------------------------------------------------------
// Case: streaming
// ---------------------------------------------------------------------------
// Host-chosen blocks, bounded internal suffix retention, and immutable
// published results: a late mask that would touch an already analysed frame is
// refused, while a future-only mask is accepted and matches a batch render.

function streaming(check) {
  const N = 128;
  const hop = 32;
  const length = 4000;
  const signal = withPulses(dualTone(length, 1000, 5000, 0.5, 0.3), [5, 1500, 2600, length - 2], 0.7);

  // Retention stays bounded by one analysis window as the stream grows.
  const editor = new SpectralEditor({ bufferSize: N, hopSize: hop, sampleRate: SAMPLE_RATE });
  let emitted = 0;
  let largestRetained = 0;
  for (let position = 0; position < length; position += 89) {
    const next = Math.min(length, position + 89);
    emitted += editor.push(signal.subarray(position, next)).length;
    largestRetained = Math.max(largestRetained, editor.retainedInputSampleCount());
  }
  emitted += editor.flush().length;
  check(emitted === length, 'streaming emits exactly the source length (' + emitted + ')');
  check(largestRetained <= N,
    'internal suffix never exceeds one analysis window (' + largestRetained + ' <= ' + N + ')');

  const edit = {
    start: 1200,
    end: 1800,
    lowFrequency: 4500,
    highFrequency: 5500,
    gain: 0.01,
    timeEdge: 300,
    frequencyEdge: 100
  };

  // --- a late edit touching an already analysed frame is refused ----------
  const guarded = new SpectralEditor({ bufferSize: N, hopSize: hop, sampleRate: SAMPLE_RATE });
  const published = [];
  published.push(guarded.push(signal.subarray(0, 700)));
  published.push(guarded.push(signal.subarray(700, 1400)));
  const publishedSnapshot = published.map(function (block) { return new Float64Array(block); });

  const acceptedLate = guarded.addMask(edit);
  check(acceptedLate === false, 'late mask touching a processed frame is rejected');

  // Published results are unchanged by the refused edit.
  const rest = [guarded.push(signal.subarray(1400)), guarded.flush()];
  const streamedAfterRefusal = concatBlocks(published.concat(rest));

  const control = new SpectralEditor({ bufferSize: N, hopSize: hop, sampleRate: SAMPLE_RATE });
  const controlOutput = renderChunked(control, signal, [700, 700, 2600]);
  check(maxAbsDifference(published[0], publishedSnapshot[0]) < 1e-12 &&
        maxAbsDifference(published[1], publishedSnapshot[1]) < 1e-12,
    'already published blocks are not mutated by a refused edit');
  check(maxAbsDifference(streamedAfterRefusal, controlOutput) < 1e-12,
    'refused edit has no effect on the rendered stream');

  // --- a future-only late edit is accepted and matches a batch render -----
  const lateEditor = new SpectralEditor({ bufferSize: N, hopSize: hop, sampleRate: SAMPLE_RATE });
  const lateBlocks = [lateEditor.push(signal.subarray(0, 800))];
  const acceptedFuture = lateEditor.addMask(edit); // mask starts well after analysed centres
  check(acceptedFuture === true, 'late mask that only affects future frames is accepted');
  lateBlocks.push(lateEditor.push(signal.subarray(800)));
  lateBlocks.push(lateEditor.flush());
  const lateOutput = concatBlocks(lateBlocks);

  const batchOutput = renderWhole(signal, {
    bufferSize: N,
    hopSize: hop,
    sampleRate: SAMPLE_RATE,
    masks: [edit]
  });
  check(lateOutput.length === batchOutput.length, 'late accepted edit keeps source length');
  check(maxAbsDifference(lateOutput, batchOutput) < 1e-12,
    'late accepted edit matches a batch render (max abs error ' +
      maxAbsDifference(lateOutput, batchOutput).toExponential(2) + ')');

  // Boundary: an edit whose time core begins one sample after the most recent
  // analysed frame centre is refused when its edge still reaches that centre,
  // and accepted once the edge stops exactly at it (weight 0).
  const boundary = new SpectralEditor({ bufferSize: N, hopSize: hop, sampleRate: SAMPLE_RATE });
  boundary.push(signal.subarray(0, 700));
  const firstCenter = boundary.firstWindowStart + N / 2;
  const lastCenter = firstCenter + (boundary.analysedFrames - 1) * hop;
  const touching = {
    start: lastCenter + 1,
    end: lastCenter + 2,
    lowFrequency: 0,
    highFrequency: SAMPLE_RATE / 2,
    gain: 0,
    timeEdge: 2,
    frequencyEdge: 0
  };
  check(boundary.addMask(touching) === false,
    'edit edge reaching an analysed frame centre is refused (weight just above 0)');
  const clear = Object.assign({}, touching, {
    start: lastCenter + 2,
    end: lastCenter + 3,
    timeEdge: 2
  });
  check(boundary.addMask(clear) === true,
    'edit whose edge stops exactly at the analysed centre is accepted (weight 0)');

  // --- masks supplied up front and before any frame are accepted ----------
  const early = new SpectralEditor({ bufferSize: N, hopSize: hop, sampleRate: SAMPLE_RATE });
  check(early.addMask(edit) === true, 'mask added before any analysis is accepted');

  // --- masks after flush are refused -------------------------------------
  const finished = new SpectralEditor({ bufferSize: N, hopSize: hop, sampleRate: SAMPLE_RATE });
  finished.push(signal.subarray(0, 500));
  finished.flush();
  check(finished.addMask(edit) === false, 'mask added after flush is refused');

  // --- chunk boundaries never change the output --------------------------
  const oneShot = renderWhole(signal, { bufferSize: N, hopSize: hop, sampleRate: SAMPLE_RATE });
  const oddChunks = renderChunked(
    new SpectralEditor({ bufferSize: N, hopSize: hop, sampleRate: SAMPLE_RATE }),
    signal,
    [1, 3, 127, 128, 129, 64, 5]
  );
  check(maxAbsDifference(oneShot, oddChunks) < 1e-12,
    'chunk sizes at and around N do not change the output');
}

module.exports = {
  cases: {
    roundtrip: roundtrip,
    masking: masking,
    streaming: streaming
  }
};
