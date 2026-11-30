'use strict';

// Regression for variable audio callback quanta fed to the Opus encoder worker.
// The worker source in src/encoderWorker.js runs inside a vm bound to the real
// compiled encoder in dist/encoderWorker.min.js (libopus + speex resampler).

const path = require('node:path');
const fs = require('node:fs');
const vm = require('node:vm');

const distPath = path.resolve(__dirname, '..', 'dist', 'encoderWorker.min.js');
const sourcePath = path.resolve(__dirname, '..', 'src', 'encoderWorker.js');
const { Module } = require(distPath);
const workerSource = fs.readFileSync(sourcePath, 'utf8');

const PRE_SKIP = 312; // libopus CELT lookahead at 48kHz, mirrored in OpusHead

function loadWorker(sandbox) {
  return vm.runInNewContext(workerSource, Object.assign({ Module, onmessage: null }, sandbox));
}

// Run the source as a ScriptProcessor worker scope and return its global object,
// exposing the onmessage entry point used in production.
function loadWorkerScope(globals) {
  const sandbox = Object.assign({ Module, onmessage: null }, globals);
  vm.createContext(sandbox);
  vm.runInContext(workerSource, sandbox);
  return sandbox;
}

// Two clearly different synthetic sounds, one per channel.
function makeStereoSounds(frameCount, startFrame) {
  const left = new Float32Array(frameCount);
  const right = new Float32Array(frameCount);
  for (let i = 0; i < frameCount; i++) {
    const index = startFrame + i;
    left[i] = 0.3 * Math.sin(index / 8);
    right[i] = 0.25 * Math.cos(index / 11 + 1.3);
  }
  return [left, right];
}

function makeMonoSound(frameCount, startFrame) {
  const channel = new Float32Array(frameCount);
  for (let i = 0; i < frameCount; i++) {
    channel[i] = 0.3 * Math.sin((startFrame + i) / 8);
  }
  return [channel];
}

// Split frameCount frames into messages following a repeating size pattern.
function chunkPlan(frameCount, sizes) {
  const plan = [];
  let position = 0;
  let patternIndex = 0;
  while (position < frameCount) {
    const size = Math.min(sizes[patternIndex++ % sizes.length], frameCount - position);
    plan.push(size);
    position += size;
  }
  return plan;
}

function newEncoder(config) {
  const worker = loadWorker({});
  return new worker.OggOpusEncoder(Object.assign({
    numberOfChannels: 2,
    originalSampleRate: 44100,
    encoderSampleRate: 48000,
    maxFramesPerPage: 40,
    serial: 7
  }, config), Module);
}

// Drive a full recording through the production encode()/encodeFinalFrame() entry.
function record(encoder, channelCount, totalFrames, sizes, soundFactory) {
  const pages = [encoder.generateIdPage(), encoder.generateCommentPage()];
  let cursor = 0;
  for (const size of chunkPlan(totalFrames, sizes)) {
    const buffers = soundFactory(size, cursor).slice(0, channelCount);
    for (const page of encoder.encode(buffers)) pages.push(page);
    cursor += size;
  }
  for (const page of encoder.encodeFinalFrame()) pages.push(page);
  return { pages, encoder };
}

function readGranule(page) {
  const view = new DataView(page.page.buffer, page.page.byteOffset, page.page.byteLength);
  return view.getUint32(10, true) * 4294967296 + view.getUint32(6, true);
}

function readPageSequence(page) {
  const view = new DataView(page.page.buffer, page.page.byteOffset, page.page.byteLength);
  return view.getUint32(18, true);
}

function isOggPage(page) {
  return Buffer.from(page.page.subarray(0, 4)).toString('latin1') === 'OggS';
}

function parseOpusHead(idPage) {
  const view = new DataView(idPage.page.buffer, idPage.page.byteOffset, idPage.page.byteLength);
  const segmentCount = view.getUint8(26);
  const bodyOffset = 27 + segmentCount;
  const signature = Buffer.from(idPage.page.subarray(bodyOffset, bodyOffset + 8)).toString('latin1');
  if (signature !== 'OpusHead') {
    throw new Error('first page is not an OpusHead page');
  }
  return {
    channels: view.getUint8(bodyOffset + 9),
    preSkip: view.getUint16(bodyOffset + 10, true),
    inputSampleRate: view.getUint32(bodyOffset + 12, true)
  };
}

// Walk Ogg lacing on data pages (everything after id/comment) to rebuild packets.
function extractPackets(pages) {
  const packets = [];
  for (const page of pages.slice(2)) {
    const view = new DataView(page.page.buffer, page.page.byteOffset, page.page.byteLength);
    const segmentCount = view.getUint8(26);
    let dataOffset = 27 + segmentCount;
    let current = [];
    for (let segment = 0; segment < segmentCount; segment++) {
      const length = view.getUint8(27 + segment);
      if (length > 0) {
        current.push(Buffer.from(page.page.subarray(dataOffset, dataOffset + length)));
      }
      dataOffset += length;
      // A lacing value below 255 terminates a packet.
      if (length < 255) {
        packets.push(Buffer.concat(current));
        current = [];
      }
    }
  }
  return packets;
}

async function run(check) {

  // ---- 1. Fixed blocks vs alternating variable blocks, 44.1kHz stereo ----
  const totalFrames = 22050; // 0.5s of input
  const expectedPlayable = Math.floor(totalFrames * 160 / 147); // 24000 @48kHz

  const fixedRun = record(
    newEncoder({ maxFramesPerPage: 8 }), 2, totalFrames, [882], makeStereoSounds
  );
  const variableRun = record(
    newEncoder({ maxFramesPerPage: 8 }), 2, totalFrames,
    [128, 256, 512, 1024, 100, 333, 64, 2000], makeStereoSounds
  );

  check(fixedRun.pages.every(isOggPage), 'fixed run emits only Ogg pages');
  check(variableRun.pages.every(isOggPage), 'variable run emits only Ogg pages');
  check(fixedRun.pages.length === variableRun.pages.length,
    'both chunkings emit the same number of pages');

  const headFixed = parseOpusHead(fixedRun.pages[0]);
  const headVariable = parseOpusHead(variableRun.pages[0]);
  check(headFixed.channels === 2 && headVariable.channels === 2, 'OpusHead records stereo');
  check(headFixed.preSkip === PRE_SKIP && headVariable.preSkip === PRE_SKIP,
    'OpusHead pre-skip matches the encoder delay');
  check(headFixed.inputSampleRate === 44100 && headVariable.inputSampleRate === 44100,
    'OpusHead keeps the 44.1kHz input rate');
  check(Buffer.from(JSON.stringify(headFixed)).equals(Buffer.from(JSON.stringify(headVariable))),
    'OpusHead is identical for both chunkings');

  const packetsFixed = extractPackets(fixedRun.pages);
  const packetsVariable = extractPackets(variableRun.pages);
  check(packetsFixed.length === packetsVariable.length && packetsFixed.length > 0,
    'both chunkings produce the same non-zero packet count');
  check(packetsFixed.every((packet, index) => packet.equals(packetsVariable[index])),
    'every Opus packet is byte-identical regardless of callback block size');

  const lastGranuleFixed = readGranule(fixedRun.pages[fixedRun.pages.length - 1]);
  const lastGranuleVariable = readGranule(variableRun.pages[variableRun.pages.length - 1]);
  check(lastGranuleFixed === lastGranuleVariable,
    'final Ogg granule is independent of the chunking');
  check(lastGranuleFixed - headFixed.preSkip === expectedPlayable,
    'final granule minus OpusHead pre-skip equals floor(N*160/147) playable frames');
  check(fixedRun.pages[fixedRun.pages.length - 1].samplePosition === lastGranuleFixed,
    'the last page samplePosition mirrors its granule position');
  check(fixedRun.encoder.resampledFrameCount === expectedPlayable,
    'resampler output counter matches the rational target with no lost or duplicated frames');
  check(fixedRun.encoder.totalInputFrames === totalFrames,
    'input counter advances by the true frame count of every message');

  // Page sequence numbers stay contiguous with the small page cap.
  check(fixedRun.pages.every((page, index) => readPageSequence(page) === index),
    'output pages keep contiguous sequence numbers');
  fixedRun.encoder.destroy();
  variableRun.encoder.destroy();

  // ---- 2. Same-rate 48kHz input: playable length equals N, chunking independent ----
  const sameRateFrames = 9723;
  const sameRateFixed = record(newEncoder({ originalSampleRate: 48000 }), 2,
    sameRateFrames, [960], makeStereoSounds);
  const sameRateVariable = record(newEncoder({ originalSampleRate: 48000 }), 2,
    sameRateFrames, [512, 1024, 129, 2048], makeStereoSounds);
  const sameRateHead = parseOpusHead(sameRateFixed.pages[0]);
  check(readGranule(sameRateFixed.pages.at(-1)) - sameRateHead.preSkip === sameRateFrames,
    'same-rate final playable length equals the input frame count N');
  check(readGranule(sameRateVariable.pages.at(-1)) === readGranule(sameRateFixed.pages.at(-1)),
    'same-rate granule is identical for fixed and variable blocks');
  const samePacketsFixed = extractPackets(sameRateFixed.pages);
  const samePacketsVariable = extractPackets(sameRateVariable.pages);
  check(samePacketsFixed.every((packet, index) => packet.equals(samePacketsVariable[index])),
    'same-rate Opus packets are identical across chunkings');
  sameRateFixed.encoder.destroy();
  sameRateVariable.encoder.destroy();

  // ---- 3. Recordings at or below the pre-skip, including an empty recording ----
  for (const shortFrames of [0, 1, 100, 441]) {
    const shortRun = record(newEncoder(), 2, shortFrames, [37], makeStereoSounds);
    const shortHead = parseOpusHead(shortRun.pages[0]);
    const shortPlayable = Math.floor(shortFrames * 160 / 147);
    check(readGranule(shortRun.pages.at(-1)) - shortHead.preSkip === shortPlayable,
      'short recording N=' + shortFrames + ' keeps granule/pre-skip accounting consistent');
    check(extractPackets(shortRun.pages).length >= 1,
      'short recording N=' + shortFrames + ' still emits at least one packet for the delay');
    shortRun.encoder.destroy();
  }

  // ---- 4. Exact resampler windows and explicit tail trimming ----
  const exactRun = record(newEncoder(), 2, 882 * 3, [882], makeStereoSounds);
  const exactHead = parseOpusHead(exactRun.pages[0]);
  check(readGranule(exactRun.pages.at(-1)) - exactHead.preSkip === Math.floor(882 * 3 * 160 / 147),
    'input aligned to full resampler windows still reports the exact playable length');
  exactRun.encoder.destroy();

  const trimRun = record(newEncoder(), 2, 2205, [300, 17, 1888], makeStereoSounds);
  const trimHead = parseOpusHead(trimRun.pages[0]);
  const trimPlayable = Math.floor(2205 * 160 / 147); // 2400
  const trimGranule = readGranule(trimRun.pages.at(-1));
  check(trimGranule - trimHead.preSkip === trimPlayable,
    'the end-of-stream granule trims internal zero padding instead of counting it');
  check(trimGranule < extractPackets(trimRun.pages).length * 960,
    'trimmed final granule is shorter than the raw padded packet timeline');
  trimRun.encoder.destroy();

  // ---- 5. Empty blocks do not advance; mismatched blocks return explicit errors ----
  const guarded = newEncoder();
  guarded.generateIdPage();
  guarded.generateCommentPage();
  const inputBefore = guarded.totalInputFrames;
  check(guarded.encode([new Float32Array(0), new Float32Array(0)]).length === 0,
    'empty blocks produce no pages');
  check(guarded.totalInputFrames === inputBefore,
    'empty blocks do not advance the input counter or any buffer');
  let mismatchError = null;
  try {
    guarded.encode([new Float32Array(10), new Float32Array(9)]);
  } catch (error) {
    mismatchError = error;
  }
  check(Boolean(mismatchError) && /mismatch/i.test(mismatchError.message),
    'unequal channel lengths throw an explicit mismatch error');
  let channelError = null;
  try {
    guarded.encode([new Float32Array(10)]);
  } catch (error) {
    channelError = error;
  }
  check(Boolean(channelError) && /channel/i.test(channelError.message),
    'a wrong channel count throws an explicit channel error');
  guarded.destroy();

  // ---- 6. The ScriptProcessor worker message surface reports the same error ----
  const workerMessages = [];
  const scriptWorker = loadWorkerScope({ postMessage: message => workerMessages.push(message) });
  check(typeof scriptWorker.onmessage === 'function', 'the source exposes a worker onmessage entry');
  scriptWorker.onmessage({ data: { command: 'init', numberOfChannels: 2, originalSampleRate: 44100, serial: 9 } });
  check(workerMessages[0] && workerMessages[0].message === 'ready', 'worker answers init with ready');
  scriptWorker.onmessage({ data: { command: 'getHeaderPages' } });
  check(workerMessages.filter(message => message.message === 'page').length === 2,
    'worker streams the id and comment pages');
  scriptWorker.onmessage({
    data: { command: 'encode', buffers: [new Float32Array(10), new Float32Array(9)] }
  });
  const workerError = workerMessages.find(message => message.message === 'error');
  check(Boolean(workerError) && /mismatch/i.test(workerError.error),
    'the worker posts an explicit error instead of corrupting its buffers');
  scriptWorker.onmessage({
    data: { command: 'encode', buffers: makeStereoSounds(128, 0) }
  });
  scriptWorker.onmessage({ data: { command: 'done' } });
  check(workerMessages.some(message => message.message === 'done'),
    'the worker finishes normally after a valid encode');
  check(workerMessages.filter(message => message.message === 'page').every(message => isOggPage(message)),
    'every worker page is a valid Ogg page');

  // ---- 7. Resampler branch where one input block is not consumed in a single call ----
  const channels = 2;
  const inputWindow = 882;
  const outputWindow = 960;
  const errorPointer = Module._malloc(4);

  function makeResampler() {
    return Module._speex_resampler_init(channels, 44100, 48000, 3, errorPointer);
  }
  function allocBuffers() {
    return {
      input: Module._malloc(inputWindow * channels * 4),
      output: Module._malloc(outputWindow * channels * 4),
      inputLength: Module._malloc(4),
      outputLength: Module._malloc(4)
    };
  }
  function fillRamp(pointer) {
    // A unique monotonic ramp makes any replayed sample immediately visible.
    for (let i = 0; i < inputWindow; i++) {
      Module.HEAPF32[(pointer >> 2) + i * channels] = i * 1e-4;
      Module.HEAPF32[(pointer >> 2) + i * channels + 1] = i * 1e-4 + 0.5;
    }
  }
  function readOutputLeft(pointer, frameCount) {
    const values = [];
    for (let i = 0; i < frameCount; i++) {
      values.push(Module.HEAPF32[(pointer >> 2) + i * channels]);
    }
    return values;
  }

  // Reference path: the whole block through one full-capacity call.
  const reference = allocBuffers();
  const referenceResampler = makeResampler();
  fillRamp(reference.input);
  Module.HEAP32[reference.inputLength >> 2] = inputWindow;
  Module.HEAP32[reference.outputLength >> 2] = outputWindow;
  Module._speex_resampler_process_interleaved_float(
    referenceResampler, reference.input, reference.inputLength,
    reference.output, reference.outputLength
  );
  check(Module.HEAP32[reference.inputLength >> 2] === inputWindow &&
    Module.HEAP32[reference.outputLength >> 2] === outputWindow,
    'a full output window lets the resampler consume the whole block in one call');
  const referenceOutput = readOutputLeft(reference.output, outputWindow);

  // Partial path: half-full output FIFO leaves only 460 of 960 frames available.
  const partial = allocBuffers();
  const partialResampler = makeResampler();
  fillRamp(partial.input);
  Module.HEAP32[partial.inputLength >> 2] = inputWindow;
  Module.HEAP32[partial.outputLength >> 2] = 460;
  Module._speex_resampler_process_interleaved_float(
    partialResampler, partial.input, partial.inputLength,
    partial.output, partial.outputLength
  );
  const firstConsumed = Module.HEAP32[partial.inputLength >> 2];
  const firstProduced = Module.HEAP32[partial.outputLength >> 2];
  check(firstConsumed < inputWindow,
    'a constrained output window makes the resampler leave part of the block unconsumed');
  check(firstProduced === 460, 'the resampler fills exactly the available output capacity');

  // Retain the unconsumed input tail and prove it still points at sample firstConsumed.
  const retainedFrames = inputWindow - firstConsumed;
  Module.HEAPF32.copyWithin(
    partial.input >> 2,
    (partial.input >> 2) + firstConsumed * channels,
    (partial.input >> 2) + inputWindow * channels
  );
  const retainedFirstValue = Module.HEAPF32[partial.input >> 2];
  check(Math.abs(retainedFirstValue - firstConsumed * 1e-4) < 1e-9,
    'the retained tail starts at the first unconsumed sample, not at replayed data');

  const firstOutput = readOutputLeft(partial.output, firstProduced);

  // Second call drains the retained tail with a full output window.
  Module.HEAP32[partial.inputLength >> 2] = retainedFrames;
  Module.HEAP32[partial.outputLength >> 2] = outputWindow;
  Module._speex_resampler_process_interleaved_float(
    partialResampler, partial.input, partial.inputLength,
    partial.output, partial.outputLength
  );
  const secondConsumed = Module.HEAP32[partial.inputLength >> 2];
  const secondProduced = Module.HEAP32[partial.outputLength >> 2];
  check(secondConsumed === retainedFrames, 'the follow-up call consumes exactly the retained tail');
  check(firstConsumed + secondConsumed === inputWindow,
    'the full block is consumed exactly once across both calls');
  check(firstProduced + secondProduced === outputWindow,
    'the full block yields exactly one output window across both calls');

  const partialOutput = firstOutput.concat(readOutputLeft(partial.output, secondProduced));
  check(partialOutput.length === referenceOutput.length,
    'the partial path reconstructs the full output length');
  let largestDifference = 0;
  for (let i = 0; i < referenceOutput.length; i++) {
    largestDifference = Math.max(largestDifference, Math.abs(partialOutput[i] - referenceOutput[i]));
  }
  check(largestDifference === 0,
    'partial-consume output is sample-identical to the single-call path, so no old sample is replayed');

  Module._speex_resampler_destroy(referenceResampler);
  Module._speex_resampler_destroy(partialResampler);
  for (const buffers of [reference, partial]) {
    Module._free(buffers.input);
    Module._free(buffers.output);
    Module._free(buffers.inputLength);
    Module._free(buffers.outputLength);
  }
  Module._free(errorPointer);

  // ---- 8. Mono recording, fixed blocks and the streaming page/flush interface ----
  const monoRun = record(
    newEncoder({ numberOfChannels: 1, maxFramesPerPage: 4 }), 1, 4410, [441], makeMonoSound
  );
  const monoHead = parseOpusHead(monoRun.pages[0]);
  check(monoHead.channels === 1, 'mono OpusHead records one channel');
  check(readGranule(monoRun.pages.at(-1)) - monoHead.preSkip === Math.floor(4410 * 160 / 147),
    'mono fixed-block recording keeps the same length accounting');
  check(monoRun.pages.length > 3, 'a small maxFramesPerPage streams intermediate pages');
  check(monoRun.pages.every((page, index) => readPageSequence(page) === index),
    'streamed mono pages keep contiguous sequence numbers');
  monoRun.encoder.destroy();

  const flushEncoder = newEncoder({ maxFramesPerPage: 40 });
  flushEncoder.generateIdPage();
  flushEncoder.generateCommentPage();
  flushEncoder.encode(makeStereoSounds(1000, 0));
  const inputFifoBeforeFlush = flushEncoder.inputFifoFrames;
  const outputFifoBeforeFlush = flushEncoder.outputFifoFrames;
  const packetsBeforeFlush = flushEncoder.encodedPackets;
  const flushedPage = flushEncoder.flush();
  check(Boolean(flushedPage) && isOggPage(flushedPage), 'flush returns a real Ogg page');
  check(flushEncoder.framesInPage === 0, 'flush closes the page and resets the in-page frame count');
  check(flushEncoder.inputFifoFrames === inputFifoBeforeFlush &&
    flushEncoder.outputFifoFrames === outputFifoBeforeFlush,
    'flush keeps the half-full input and output FIFOs intact');
  flushEncoder.encode(makeStereoSounds(1000, 1000));
  check(flushEncoder.encodedPackets > packetsBeforeFlush,
    'encoding continues and emits further packets after flush');
  const flushPages = [flushedPage].concat(flushEncoder.encodeFinalFrame());
  const flushGranule = readGranule(flushPages.at(-1));
  check(flushGranule - PRE_SKIP === Math.floor(2000 * 160 / 147),
    'the flushed stream still reports the playable length of the full un-split recording');
  flushEncoder.destroy();

  // ---- 9. Buffers are fixed windows and do not grow with recording length ----
  const capacityEncoder = newEncoder();
  const inputCapacity = capacityEncoder.inputFifo.length;
  const outputCapacity = capacityEncoder.outputFifo.length;
  const longRun = record(capacityEncoder, 2, 44100 * 3, [333, 1024, 77], makeStereoSounds);
  check(longRun.encoder.inputFifo.length === inputCapacity &&
    longRun.encoder.outputFifo.length === outputCapacity,
    'FIFO capacity stays at one fixed window regardless of recording duration');
  check(inputCapacity === 882 * 2 && outputCapacity === 960 * 2,
    'the fixed windows are sized for one resampler input and one encoder output frame');
  longRun.encoder.destroy();
}

module.exports = {
  run: run
};
