'use strict';

/*
 * Regression check for variable audio callback quantum in the Opus recorder.
 *
 * Run via task_review/js-driver.cjs (see task_review/run.sh):
 *   node task_review/js-driver.cjs checks/variable_quantum.cjs
 *
 * The encoding worker is executed FROM SOURCE (src/encoderWorker.js) inside a
 * vm context, while the real libopus + speexDSP encoder is bound from the
 * accompanying compiled artifact (dist/encoderWorker.min.js -> Module).
 *
 * Covered contract:
 *   - AudioWorklet and ScriptProcessor entries share the same frame-accurate
 *     pipeline keyed by each message's real frame count.
 *   - Stereo channels of one message must be equal length; mismatch is an
 *     explicit error; empty blocks do not advance.
 *   - 44.1 kHz input is encoded at 48 kHz; resampler consume/produce counts
 *     drive streaming residuals; Opus is called per full 20 ms frame.
 *   - For cumulative input N frames the playable length is
 *     floor(N * 160 / 147) 48 kHz frames (N at equal rates); the last Ogg
 *     granule minus the OpusHead pre-skip equals that value for every chunking
 *     and edge case.
 *   - Fixed vs alternating block sizes produce byte-identical Opus packets and
 *     identical final audio position.
 *   - A resampler call that consumes only part of a block is handled without
 *     re-consuming old samples.
 *   - The real src/recorder.js ScriptProcessor production entry is driven
 *     end-to-end with stubbed browser globals and the source worker bridge.
 */

const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');

const REPO_ROOT = path.join(__dirname, '..');
const SOURCE_PATH = path.join(REPO_ROOT, 'src', 'encoderWorker.js');
const WORKER_SOURCE = fs.readFileSync(SOURCE_PATH, 'utf8');

// The compiled artifact ships the real libopus/speex WebAssembly module and
// exports it as `Module` (its bundled worker copy is not used by this check).
const { Module } = require(path.join(REPO_ROOT, 'dist', 'encoderWorker.min.js'));

const PRE_SKIP_EXPECTED = 3840; // value historically written by generateIdPage()
const RATIO_441_TO_48 = 48000 / 44100; // = 160/147

// ---------------------------------------------------------------------------
// Ogg page / Opus packet parsing
// ---------------------------------------------------------------------------

function parseOggPages(pageObjects) {
  const pages = [];
  pageObjects.forEach((pageObject, index) => {
    const page = pageObject.page || pageObject;
    if (!page || typeof page.subarray !== 'function' || Buffer.from(page.subarray(0, 4)).toString('latin1') !== 'OggS') {
      const preview = page ? Buffer.from(page.subarray(0, Math.min(16, page.length || 0))).toString('hex') : String(page);
      throw new Error('page #' + index + ' is missing the OggS capture pattern (type=' + (page && page.constructor && page.constructor.name) + ', len=' + (page && page.length) + ', head=' + preview + ')');
    }
    const view = new DataView(page.buffer, page.byteOffset, page.byteLength);
    const granule = Number(view.getBigInt64(6, true));
    const headerType = page[5];
    const serial = view.getUint32(14, true);
    const sequence = view.getUint32(18, true);
    const segmentCount = page[26];
    const segmentTable = page.subarray(27, 27 + segmentCount);

    let dataOffset = 27 + segmentCount;
    const packets = [];
    let current = [];
    for (let i = 0; i < segmentCount; i++) {
      const segmentLength = segmentTable[i];
      current.push(Buffer.from(page.subarray(dataOffset, dataOffset + segmentLength)));
      dataOffset += segmentLength;
      if (segmentLength < 255) {
        packets.push(Buffer.concat(current));
        current = [];
      }
    }
    if (current.length > 0) {
      packets.push(Buffer.concat(current));
    }

    pages.push({ page, headerType, granule, serial, sequence, packets });
  });
  return pages;
}

function splitOggBlob(blob) {
  const pages = [];
  let offset = 0;
  while (offset < blob.length) {
    if (Buffer.from(blob.subarray(offset, offset + 4)).toString('latin1') !== 'OggS') {
      throw new Error('recorder blob is not a concatenated Ogg stream at offset ' + offset);
    }
    const segmentCount = blob[offset + 26];
    let dataLength = 0;
    for (let i = 0; i < segmentCount; i++) {
      dataLength += blob[offset + 27 + i];
    }
    const pageLength = 27 + segmentCount + dataLength;
    pages.push({ page: blob.subarray(offset, offset + pageLength) });
    offset += pageLength;
  }
  return pages;
}

function readOpusHead(parsedPages) {
  const headPacket = parsedPages[0].packets[0];
  if (headPacket.toString('latin1', 0, 8) !== 'OpusHead') {
    throw new Error('first packet is not OpusHead');
  }
  return {
    version: headPacket[8],
    channels: headPacket[9],
    preSkip: headPacket.readUInt16LE(10),
    sampleRate: headPacket.readUInt32LE(12)
  };
}

function audioPacketsOf(parsedPages) {
  const packets = [];
  for (const page of parsedPages) {
    for (const packet of page.packets) {
      const magic = packet.toString('latin1', 0, 8);
      if (magic === 'OpusHead' || magic === 'OpusTags') {
        continue;
      }
      packets.push(packet);
    }
  }
  return packets;
}

function packetsEqual(a, b) {
  return a.length === b.length && a.every((packet, index) => packet.equals(b[index]));
}

function playable48(n, inputRate) {
  if (inputRate === 48000) {
    return n;
  }
  return Math.floor((n * 48000) / inputRate);
}

// ---------------------------------------------------------------------------
// Deterministic synthesized signals: two distinctly different sounds
// ---------------------------------------------------------------------------

function twoChannelSignals(frameCount, sampleRate) {
  const left = new Float32Array(frameCount);
  const right = new Float32Array(frameCount);
  for (let i = 0; i < frameCount; i++) {
    const t = i / sampleRate;
    // Left: 220 Hz tone with a slow vibrato.
    left[i] = 0.35 * Math.sin(2 * Math.PI * 220 * t + 0.4 * Math.sin(2 * Math.PI * 5 * t));
    // Right: 330 Hz fundamental plus a 660 Hz harmonic, different envelope.
    right[i] = 0.3 * Math.sin(2 * Math.PI * 330 * t) + 0.12 * Math.sin(2 * Math.PI * 660 * t);
  }
  return [left, right];
}

function markerSignals(frameCount) {
  // i / 8192 is exactly representable in float32 for these indices, so the
  // resampler input spy can recover the global frame index of each window.
  const left = new Float32Array(frameCount);
  const right = new Float32Array(frameCount);
  for (let i = 0; i < frameCount; i++) {
    left[i] = i / 8192;
    right[i] = -i / 8192;
  }
  return [left, right];
}

// ---------------------------------------------------------------------------
// Chunk plans (every plan partitions exactly N frames)
// ---------------------------------------------------------------------------

function fixedBlockPlan(totalFrames, blockSize) {
  const plan = [];
  let remaining = totalFrames;
  while (remaining > 0) {
    const size = Math.min(blockSize, remaining);
    plan.push(size);
    remaining -= size;
  }
  return plan;
}

function alternatingBlockPlan(totalFrames) {
  // Deliberately mixes tiny quanta (3, 13, 64, 77), the 10 ms input window
  // (441), a full 20 ms input window (882), and a long callback block (4096).
  const pattern = [128, 256, 64, 441, 100, 300, 128, 512, 77, 200, 13, 882, 1000, 3, 4096];
  const plan = [];
  let sum = 0;
  while (sum + pattern[0] < totalFrames && plan.length < 10000) {
    for (const size of pattern) {
      if (sum + size > totalFrames) {
        break;
      }
      plan.push(size);
      sum += size;
    }
    if (sum === totalFrames) {
      break;
    }
  }
  if (sum < totalFrames) {
    plan.push(totalFrames - sum);
  }
  return plan;
}

function assertPlanSums(check, plan, totalFrames, label) {
  const sum = plan.reduce((acc, size) => acc + size, 0);
  check(sum === totalFrames, label + ': chunk plan partitions N=' + totalFrames + ' exactly (sum=' + sum + ')');
}

// ---------------------------------------------------------------------------
// Source-worker loading and direct OggOpusEncoder runs
// ---------------------------------------------------------------------------

function createSourceEncoder(config) {
  const workerExports = vm.runInNewContext(
    WORKER_SOURCE,
    { Module, onmessage: null },
    { filename: 'src/encoderWorker.js' }
  );
  const encoder = new workerExports.OggOpusEncoder(config, Module);
  return { workerExports, encoder };
}

function runDirectRecording(options) {
  const {
    check,
    label,
    totalFrames,
    sampleRate,
    plan,
    channels = 2,
    maxFramesPerPage = 1,
    signalFactory = twoChannelSignals,
    configOverrides = {}
  } = options;

  assertPlanSums(check, plan, totalFrames, label);

  const { encoder } = createSourceEncoder(Object.assign({
    numberOfChannels: channels,
    originalSampleRate: sampleRate,
    encoderSampleRate: 48000,
    encoderFrameSize: 20,
    maxFramesPerPage,
    serial: 0x5eed0000 + totalFrames % 0xffff,
    resampleQuality: 3
  }, configOverrides));

  const signals = signalFactory(totalFrames, sampleRate);
  const pageObjects = [encoder.generateIdPage(), encoder.generateCommentPage()];

  let offset = 0;
  for (const blockSize of plan) {
    const messageBuffers = [];
    for (let channel = 0; channel < channels; channel++) {
      messageBuffers.push(signals[channel].subarray(offset, offset + blockSize));
    }
    const pages = encoder.encode(messageBuffers);
    for (const page of pages) {
      pageObjects.push(page);
    }
    offset += blockSize;
  }

  const finalPages = encoder.encodeFinalFrame();
  for (const page of finalPages) {
    pageObjects.push(page);
  }

  const parsed = parseOggPages(pageObjects);
  const head = readOpusHead(parsed);
  const packets = audioPacketsOf(parsed);
  const lastPage = parsed[parsed.length - 1];
  const expectedPlayable = playable48(totalFrames, sampleRate);

  encoder.destroy();

  return { parsed, head, packets, lastPage, expectedPlayable, pageObjects };
}

function assertGranuleContract(check, result, label) {
  const measured = result.lastPage.granule - result.head.preSkip;
  check(
    measured === result.expectedPlayable,
    label + ': last granule ' + result.lastPage.granule +
      ' minus pre-skip ' + result.head.preSkip + ' = ' + measured +
      ' matches playable N-derived length ' + result.expectedPlayable
  );
  check(
    (result.lastPage.headerType & 0x04) === 0x04,
    label + ': final page carries the EOS flag (headerType=0x' + result.lastPage.headerType.toString(16) + ')'
  );
  check(result.lastPage.granule >= 0, label + ': final granule is non-negative (' + result.lastPage.granule + ')');

  let monotonic = true;
  let previous = -1;
  for (const page of result.parsed) {
    if (page.granule < previous) {
      monotonic = false;
      break;
    }
    previous = page.granule;
  }
  check(monotonic, label + ': page granules are monotonic non-decreasing');
}

// ---------------------------------------------------------------------------
// Production entry: the ScriptProcessor worker onmessage handler from source
// ---------------------------------------------------------------------------

async function checkScriptProcessorEntry(check, sharedDirectResult) {
  const messages = [];
  const sandbox = {
    Module,
    onmessage: null,
    console,
    postMessage: (message) => { messages.push(message); },
    close: () => { messages.push({ message: 'close' }); }
  };
  vm.createContext(sandbox);
  vm.runInContext(WORKER_SOURCE, sandbox, { filename: 'src/encoderWorker.js' });

  check(typeof sandbox.onmessage === 'function', 'ScriptProcessor production entry exposes the worker onmessage handler');

  const N = 882;
  const [left, right] = twoChannelSignals(N, 44100);

  sandbox.onmessage({ data: {
    command: 'init',
    numberOfChannels: 2,
    originalSampleRate: 44100,
    encoderSampleRate: 48000,
    encoderFrameSize: 20,
    maxFramesPerPage: 1,
    serial: 0x5c11
  } });
  check(messages.some((m) => m.message === 'ready'), 'ScriptProcessor entry: init returns ready');

  sandbox.onmessage({ data: { command: 'getHeaderPages' } });

  // Two equal-length messages that together are exactly one 20 ms input window.
  sandbox.onmessage({ data: { command: 'encode', buffers: [left.subarray(0, 441), right.subarray(0, 441)] } });
  sandbox.onmessage({ data: { command: 'encode', buffers: [left.subarray(441), right.subarray(441)] } });

  // A mismatched message must be explicitly reported as an error status and
  // must not advance the stream.
  const messageCountBeforeMismatch = messages.length;
  sandbox.onmessage({ data: {
    command: 'encode',
    buffers: [left.subarray(0, 100), new Float32Array(99)]
  } });
  const errorMessage = messages.slice(messageCountBeforeMismatch).find((m) => m.message === 'error');
  check(!!errorMessage && /length mismatch/i.test(String(errorMessage.error)),
    'ScriptProcessor entry: unequal channel lengths return an explicit error (' + (errorMessage && errorMessage.error) + ')');

  // An empty message must be accepted without advancing.
  const pagesBeforeEmpty = messages.filter((m) => m.message === 'page').length;
  sandbox.onmessage({ data: { command: 'encode', buffers: [new Float32Array(0), new Float32Array(0)] } });
  check(messages.filter((m) => m.message === 'page').length === pagesBeforeEmpty,
    'ScriptProcessor entry: empty block posts no pages and advances nothing');

  sandbox.onmessage({ data: { command: 'done' } });
  check(messages.some((m) => m.message === 'done'), 'ScriptProcessor entry: done returns the done status');

  const pageMessages = messages.filter((m) => m.message === 'page');
  check(pageMessages.length >= 3, 'ScriptProcessor entry: posted OpusHead, OpusTags and audio pages (' + pageMessages.length + ' pages)');
  check(pageMessages.every((m) => m.page && Buffer.from(m.page.subarray(0, 4)).toString('latin1') === 'OggS'),
    'ScriptProcessor entry: every posted page starts with OggS');

  const parsed = parseOggPages(pageMessages);
  const head = readOpusHead(parsed);
  const lastPage = parsed[parsed.length - 1];
  check(head.preSkip === PRE_SKIP_EXPECTED, 'ScriptProcessor entry: OpusHead pre-skip is ' + PRE_SKIP_EXPECTED);
  check(lastPage.granule - head.preSkip === playable48(N, 44100),
    'ScriptProcessor entry: final granule/pre-skip matches N-derived playable length');

  const entryPackets = audioPacketsOf(parsed);
  check(packetsEqual(entryPackets, sharedDirectResult.packets),
    'ScriptProcessor message entry produces the same Opus packets as the direct source API for the same chunks');
}

// ---------------------------------------------------------------------------
// Production entry: the AudioWorklet processor class registered from source
// ---------------------------------------------------------------------------

function checkAudioWorkletEntry(check, referencePackets) {
  const postedMessages = [];
  const postedPages = [];

  class FakePort {
    constructor() {
      this.onmessage = null;
    }
    postMessage(message) {
      if (message && message.message === 'page') {
        postedPages.push(message);
      } else {
        postedMessages.push(message);
      }
    }
  }

  class FakeAudioWorkletProcessor {
    constructor() {
      this.port = new FakePort();
    }
  }

  let RegisteredWorklet = null;
  const sandbox = {
    Module,
    console,
    AudioWorkletProcessor: FakeAudioWorkletProcessor,
    registerProcessor: (name, processorClass) => {
      check(name === 'encoder-worklet', 'AudioWorklet registers the processor as "encoder-worklet"');
      RegisteredWorklet = processorClass;
    }
  };
  vm.createContext(sandbox);
  vm.runInContext(WORKER_SOURCE, sandbox, { filename: 'src/encoderWorker.js' });

  check(typeof RegisteredWorklet === 'function', 'AudioWorklet source defines and registers EncoderWorklet');

  const processor = new RegisteredWorklet();
  check(typeof processor.process === 'function', 'AudioWorklet processor exposes process()');

  processor.port.onmessage({ data: {
    command: 'init',
    numberOfChannels: 2,
    originalSampleRate: 44100,
    encoderSampleRate: 48000,
    encoderFrameSize: 20,
    maxFramesPerPage: 1,
    serial: 0x7070
  } });
  check(postedMessages.some((m) => m.message === 'ready'), 'AudioWorklet entry: init posts ready');

  processor.port.onmessage({ data: { command: 'getHeaderPages' } });

  // Drive process() with the alternating block plan for N=882.
  const N = 882;
  const [left, right] = twoChannelSignals(N, 44100);
  const plan = [128, 128, 128, 128, 128, 128, 114];
  assertPlanSums(check, plan, N, 'AudioWorklet alternating quantum');

  let offset = 0;
  let allProcessCallsKeptAlive = true;
  for (const blockSize of plan) {
    const inputs = [[
      left.subarray(offset, offset + blockSize),
      right.subarray(offset, offset + blockSize)
    ]];
    const keepAlive = processor.process(inputs);
    if (keepAlive !== true) {
      allProcessCallsKeptAlive = false;
    }
    offset += blockSize;
  }
  check(offset === N, 'AudioWorklet: all ' + plan.length + ' render quanta were fed with real lengths');
  check(allProcessCallsKeptAlive, 'AudioWorklet: process() keeps the processor alive for every quantum');

  processor.port.onmessage({ data: { command: 'done' } });
  check(postedMessages.some((m) => m.message === 'done'), 'AudioWorklet entry: done posts done');
  check(postedMessages.some((m) => m.message === 'error') === false, 'AudioWorklet entry: no error status for alternating quanta');

  const parsed = parseOggPages(postedPages);
  const head = readOpusHead(parsed);
  const lastPage = parsed[parsed.length - 1];
  check(lastPage.granule - head.preSkip === playable48(N, 44100),
    'AudioWorklet entry: final granule/pre-skip matches the N-derived playable length');

  const workletPackets = audioPacketsOf(parsed);
  check(packetsEqual(workletPackets, referencePackets),
    'AudioWorklet process() produces byte-identical Opus packets to the direct pipeline for the same chunking');
}

// ---------------------------------------------------------------------------
// Resampler partial-consumption branch (real resampler, forced short consume)
// ---------------------------------------------------------------------------

function checkPartialResamplerConsumption(check) {
  const N = 1000;
  const plan = [128, 256, 64, 441, 111]; // sums to 1000
  assertPlanSums(check, plan, N, 'partial-consumption plan');

  // Baseline: the same marker signal and chunk plan through the real resampler
  // with no consumption wrapping.
  const baseline = runDirectRecording({
    check,
    label: 'partial-branch baseline',
    totalFrames: N,
    sampleRate: 44100,
    plan,
    channels: 2,
    maxFramesPerPage: 1,
    signalFactory: markerSignals
  });

  // Wrap the REAL resampler entry so each call is asked to consume at most 37
  // frames even when the window is larger. The worker still calls the real
  // function, so the bound encoder/resampler is the shipped WASM one.
  const realProcess = Module._speex_resampler_process_interleaved_float;
  const callLog = [];
  const wrappedProcess = function wrappedResampler(rs, inputPointer, inputLengthPointer, outputPointer, outputLengthPointer) {
    const offered = Module.HEAP32[inputLengthPointer >> 2] >>> 0;
    const firstMarker = Module.HEAPF32[inputPointer >> 2];
    const forcedConsumeCap = 37;
    if (offered > forcedConsumeCap) {
      Module.HEAP32[inputLengthPointer >> 2] = forcedConsumeCap;
    }
    const result = realProcess.call(Module, rs, inputPointer, inputLengthPointer, outputPointer, outputLengthPointer);
    const consumed = Module.HEAP32[inputLengthPointer >> 2] >>> 0;
    callLog.push({ offered, consumed, firstMarker });
    return result;
  };

  Module._speex_resampler_process_interleaved_float = wrappedProcess;
  let wrapped;
  try {
    wrapped = runDirectRecording({
      check,
      label: 'partial-consumption wrapped',
      totalFrames: N,
      sampleRate: 44100,
      plan,
      channels: 2,
      maxFramesPerPage: 1,
      signalFactory: markerSignals
    });
  } finally {
    Module._speex_resampler_process_interleaved_float = realProcess;
  }

  check(callLog.length > plan.length, 'partial branch: resampler was invoked in many short consumption steps (' + callLog.length + ' calls)');
  check(callLog.some((call) => call.consumed < call.offered), 'partial branch: at least one resampler call did not consume the whole offered block');

  // Marker continuity proves every source frame is presented exactly once and
  // in order: the first sample of each window must be the marker of the frame
  // immediately after the previously consumed range.
  let nextMarkerIndex = 0;
  let markersContiguous = true;
  let totalConsumed = 0;
  for (const call of callLog) {
    const expectedMarker = nextMarkerIndex / 8192;
    if (Math.abs(call.firstMarker - expectedMarker) > 1e-6) {
      markersContiguous = false;
      break;
    }
    nextMarkerIndex += call.consumed;
    totalConsumed += call.consumed;
  }
  check(markersContiguous, 'partial branch: window start markers advance contiguously (no repeated/skipped old samples)');
  check(totalConsumed === N, 'partial branch: the resampler consumed all ' + N + ' source frames exactly once (total=' + totalConsumed + ')');

  check(packetsEqual(wrapped.packets, baseline.packets),
    'partial branch: forced partial consumption yields the same Opus packets as uninterrupted chunking');
  check(wrapped.lastPage.granule - wrapped.head.preSkip === playable48(N, 44100),
    'partial branch: granule/pre-skip contract still holds (' + (wrapped.lastPage.granule - wrapped.head.preSkip) + ' vs ' + playable48(N, 44100) + ')');
}

// ---------------------------------------------------------------------------
// End-to-end real src/recorder.js ScriptProcessor entry with stubbed browser
// environment and a source-worker bridge (real Module encoder)
// ---------------------------------------------------------------------------

async function checkRecorderProductionEntry(check) {
  class FakeGainNode {
    constructor() {
      this.gain = { setTargetAtTime() {} };
    }
    connect() {}
    disconnect() {}
  }

  class FakeAudioNode {
    constructor() {
      this.onaudioprocess = null;
    }
    connect() {}
    disconnect() {}
  }

  let scriptProcessorNode = null;
  class FakeAudioContext {
    constructor() {
      this.sampleRate = 44100;
      this.currentTime = 0;
      this.destination = {};
    }
    resume() { return Promise.resolve(); }
    close() { return Promise.resolve(); }
    createGain() { return new FakeGainNode(); }
    createScriptProcessor() {
      scriptProcessorNode = new FakeAudioNode();
      return scriptProcessorNode;
    }
    createMediaStreamSource() { return new FakeAudioNode(); }
  }

  const fakeMediaStream = { getTracks: () => [{ stop() {} }] };
  const fakeNavigator = {
    mediaDevices: { getUserMedia: async () => fakeMediaStream }
  };

  // Bridge the real Recorder's `new Worker(path)` to a vm instance of the
  // source encoder worker; postMessage round-trips synchronously.
  class FakeWorker {
    constructor() {
      this._listeners = new Set();
      const sandbox = {
        Module,
        onmessage: null,
        console,
        postMessage: (message) => this._deliver(message),
        close: () => {}
      };
      vm.createContext(sandbox);
      vm.runInContext(WORKER_SOURCE, sandbox, { filename: 'src/encoderWorker.js' });
      this._onWorkerMessage = sandbox.onmessage;
    }
    addEventListener(type, listener) {
      if (type === 'message') {
        this._listeners.add(listener);
      }
    }
    removeEventListener(type, listener) {
      if (type === 'message') {
        this._listeners.delete(listener);
      }
    }
    start() {}
    postMessage(data) {
      this._onWorkerMessage({ data });
    }
    terminate() {}
    _deliver(message) {
      for (const listener of this._listeners) {
        listener({ data: message });
      }
    }
  }

  const previousAudioContext = globalThis.AudioContext;
  const previousWorker = globalThis.Worker;
  const previousNavigatorDescriptor = Object.getOwnPropertyDescriptor(globalThis, 'navigator');
  // recorder.js captures `global.AudioContext` at module load, so install the
  // browser stubs BEFORE requiring the production entry.
  Object.defineProperty(globalThis, 'AudioContext', { value: FakeAudioContext, configurable: true, writable: true });
  Object.defineProperty(globalThis, 'Worker', { value: FakeWorker, configurable: true, writable: true });
  Object.defineProperty(globalThis, 'navigator', { value: fakeNavigator, configurable: true, writable: true });

  const Recorder = require(path.join(REPO_ROOT, 'src', 'recorder.js'));

  try {
    const recorder = new Recorder({
      numberOfChannels: 2,
      encoderPath: 'checks/variable_quantum.cjs::source-worker-bridge',
      serial: 0x5ec00d
    });
    const encoderErrors = [];
    let deliveredBlob = null;
    let stopped = false;
    recorder.ondataavailable = (blob) => { deliveredBlob = blob; };
    recorder.onstop = () => { stopped = true; };
    recorder.onencodererror = (error) => { encoderErrors.push(error); };

    await recorder.start();
    check(recorder.state === 'recording', 'Recorder production entry reaches state "recording"');
    check(!!scriptProcessorNode && typeof scriptProcessorNode.onaudioprocess === 'function',
      'ScriptProcessor node wires onaudioprocess to Recorder.encodeBuffers');

    // Feed alternating-size blocks through the REAL onaudioprocess entry.
    const N = 882;
    const [left, right] = twoChannelSignals(N, 44100);
    const plan = [128, 128, 128, 128, 128, 128, 114];
    let offset = 0;
    for (const blockSize of plan) {
      const inputBuffer = {
        numberOfChannels: 2,
        getChannelData: (channel) => (channel === 0 ? left : right).subarray(offset, offset + blockSize)
      };
      scriptProcessorNode.onaudioprocess({ inputBuffer });
      offset += blockSize;
    }
    check(offset === N, 'Recorder ScriptProcessor: all real blocks delivered (' + offset + ' frames)');

    await recorder.stop();
    check(stopped, 'Recorder.stop() completes and fires onstop');
    check(encoderErrors.length === 0, 'Recorder ScriptProcessor integration reports no encoder errors');
    check(deliveredBlob instanceof Uint8Array && deliveredBlob.length > 64,
      'Recorder delivers the complete Ogg Opus blob via ondataavailable (' + (deliveredBlob && deliveredBlob.length) + ' bytes)');

    const blobPages = parseOggPages(splitOggBlob(deliveredBlob));
    const head = readOpusHead(blobPages);
    const lastPage = blobPages[blobPages.length - 1];
    check(head.channels === 2 && head.sampleRate === 44100,
      'Recorder blob OpusHead declares 2 channels and the 44.1 kHz input rate');
    check(lastPage.granule - head.preSkip === playable48(N, 44100),
      'End-to-end Recorder ScriptProcessor blob: last granule minus pre-skip equals ' + playable48(N, 44100));
    check(recorder.encodedSamplePosition > 0, 'Recorder.encodedSamplePosition tracks the published Ogg position (' + recorder.encodedSamplePosition + ')');
  } finally {
    if (previousAudioContext === undefined) {
      delete globalThis.AudioContext;
    } else {
      Object.defineProperty(globalThis, 'AudioContext', { value: previousAudioContext, configurable: true, writable: true });
    }
    if (previousWorker === undefined) {
      delete globalThis.Worker;
    } else {
      Object.defineProperty(globalThis, 'Worker', { value: previousWorker, configurable: true, writable: true });
    }
    if (previousNavigatorDescriptor) {
      Object.defineProperty(globalThis, 'navigator', previousNavigatorDescriptor);
    }
  }
}

// ---------------------------------------------------------------------------
// run(check): the js-driver entry convention
// ---------------------------------------------------------------------------

async function run(check) {
  check(typeof Module._opus_encode_float === 'function' &&
        typeof Module._opus_encoder_create === 'function' &&
        typeof Module._speex_resampler_process_interleaved_float === 'function',
    'compiled artifact binds the real libopus + speexDSP encoder functions');

  // ---- Main comparison: N=20000 @44.1 kHz, two distinct stereo sounds ----
  const N_MAIN = 20000;
  const fixedPlan = fixedBlockPlan(N_MAIN, 256); // 78 x 256 + 32
  const alternatingPlan = alternatingBlockPlan(N_MAIN);

  const fixedResult = runDirectRecording({
    check,
    label: 'main fixed blocks (256)',
    totalFrames: N_MAIN,
    sampleRate: 44100,
    plan: fixedPlan,
    channels: 2,
    maxFramesPerPage: 1
  });

  const alternatingResult = runDirectRecording({
    check,
    label: 'main alternating quantum',
    totalFrames: N_MAIN,
    sampleRate: 44100,
    plan: alternatingPlan,
    channels: 2,
    maxFramesPerPage: 1
  });

  check(fixedResult.head.preSkip === PRE_SKIP_EXPECTED, 'OpusHead records pre-skip=' + PRE_SKIP_EXPECTED);
  check(fixedResult.head.channels === 2 && fixedResult.head.sampleRate === 44100,
    'OpusHead records 2 channels and original 44100 Hz rate');
  check(fixedResult.head.preSkip === alternatingResult.head.preSkip, 'both chunkings write the same OpusHead pre-skip');
  check(fixedResult.lastPage.granule === alternatingResult.lastPage.granule,
    'both chunkings reach the same final Ogg granule (' + fixedResult.lastPage.granule + ')');
  check(packetsEqual(fixedResult.packets, alternatingResult.packets),
    'fixed vs alternating blocks produce byte-identical Opus packets (' + fixedResult.packets.length + ' packets)');
  assertGranuleContract(check, fixedResult, 'main fixed');
  assertGranuleContract(check, alternatingResult, 'main alternating');

  // Same audio with default page grouping (up to 40 frames/page) must keep
  // packet contents and the final granule contract.
  const groupedResult = runDirectRecording({
    check,
    label: 'main alternating grouped pages (40/page)',
    totalFrames: N_MAIN,
    sampleRate: 44100,
    plan: alternatingPlan,
    channels: 2,
    maxFramesPerPage: 40
  });
  check(packetsEqual(groupedResult.packets, alternatingResult.packets),
    'page grouping does not change encoded Opus packets');
  assertGranuleContract(check, groupedResult, 'main grouped');

  // ---- Exact whole-packet input with three different chunkings (N=882) ----
  const N_PACKET = 882; // 882 * 160/147 = 960 -> exactly one 20 ms 48k frame
  const packetChunkings = [
    [N_PACKET],
    [441, 441],
    [128, 128, 128, 128, 128, 128, 114]
  ];
  const packetResults = packetChunkings.map((plan, index) => runDirectRecording({
    check,
    label: 'exact-packet chunking #' + (index + 1) + ' ' + JSON.stringify(plan),
    totalFrames: N_PACKET,
    sampleRate: 44100,
    plan,
    channels: 2,
    maxFramesPerPage: 1
  }));
  packetResults.forEach((result, index) => {
    assertGranuleContract(check, result, 'exact-packet #' + (index + 1));
    check(result.packets.length === 1, 'exact-packet input yields exactly one Opus packet (got ' + result.packets.length + ')');
  });
  check(packetsEqual(packetResults[0].packets, packetResults[1].packets) &&
        packetsEqual(packetResults[0].packets, packetResults[2].packets),
    'exact-packet input: all three chunkings produce identical Opus packets');

  // ---- Recordings shorter than the original pre-skip and tiny inputs ----
  for (const tinyN of [441, 120, 1]) {
    const tiny = runDirectRecording({
      check,
      label: 'tiny recording N=' + tinyN,
      totalFrames: tinyN,
      sampleRate: 44100,
      plan: [tinyN],
      channels: 2,
      maxFramesPerPage: 1
    });
    const expected = playable48(tinyN, 44100);
    check(expected < PRE_SKIP_EXPECTED, 'tiny case N=' + tinyN + ' has playable length ' + expected + ' < pre-skip ' + PRE_SKIP_EXPECTED);
    assertGranuleContract(check, tiny, 'tiny N=' + tinyN);
  }

  // ---- Equal-rate (48 kHz) input: playable length equals N ----
  const N_SAME = 9600; // 10 x 960 frames
  const sameFixed = runDirectRecording({
    check,
    label: '48k same-rate fixed',
    totalFrames: N_SAME,
    sampleRate: 48000,
    plan: fixedBlockPlan(N_SAME, 960),
    channels: 2,
    maxFramesPerPage: 1
  });
  const sameAlternatingPlan = alternatingBlockPlan(N_SAME);
  const sameAlt = runDirectRecording({
    check,
    label: '48k same-rate alternating',
    totalFrames: N_SAME,
    sampleRate: 48000,
    plan: sameAlternatingPlan,
    channels: 2,
    maxFramesPerPage: 1
  });
  check(sameFixed.expectedPlayable === N_SAME && sameAlt.expectedPlayable === N_SAME,
    'same-rate 48 kHz input: playable length equals cumulative N=' + N_SAME);
  check(packetsEqual(sameFixed.packets, sameAlt.packets), '48 kHz input: chunking-independent Opus packets');
  assertGranuleContract(check, sameFixed, '48k fixed');
  assertGranuleContract(check, sameAlt, '48k alternating');

  // ---- Mono remains available through the same pipeline ----
  const N_MONO = 4410; // 4410 * 160/147 = 4800 -> five 20 ms frames
  const monoFixed = runDirectRecording({
    check,
    label: 'mono fixed',
    totalFrames: N_MONO,
    sampleRate: 44100,
    plan: fixedBlockPlan(N_MONO, 441),
    channels: 1,
    maxFramesPerPage: 2
  });
  const monoAlt = runDirectRecording({
    check,
    label: 'mono alternating',
    totalFrames: N_MONO,
    sampleRate: 44100,
    plan: [128, 256, 64, 441, 100, 300, 128, 512, 77, 200, 13, 882, 1000, 3, 306],
    channels: 1,
    maxFramesPerPage: 2
  });
  check(monoFixed.packets.length >= 1 && monoAlt.packets.length >= 1,
    'mono pipeline emits Opus packets (' + monoFixed.packets.length + '/' + monoAlt.packets.length + ')');
  check(packetsEqual(monoFixed.packets, monoAlt.packets), 'mono: fixed vs alternating blocks produce identical packets');
  assertGranuleContract(check, monoFixed, 'mono fixed');
  assertGranuleContract(check, monoAlt, 'mono alternating');

  // The documented interleave interface stays present on the source encoder.
  const { encoder: interfaceEncoder } = createSourceEncoder({
    numberOfChannels: 2, originalSampleRate: 44100, maxFramesPerPage: 1, serial: 1
  });
  check(typeof interfaceEncoder.interleave === 'function', 'OggOpusEncoder.interleave interface remains available');
  const interleaved = interfaceEncoder.interleave([
    Float32Array.of(0.25, 0.5),
    Float32Array.of(0.75, 1.0)
  ], 2);
  check(interleaved.length === 4 && interleaved[0] === 0.25 && interleaved[1] === 0.75 && interleaved[2] === 0.5 && interleaved[3] === 1.0,
    'interleave() uses the real frame count and channel order');
  interfaceEncoder.destroy();

  // The encoder is still usable after a rejected message.
  const recoveryEncoder = createSourceEncoder({
    numberOfChannels: 2, originalSampleRate: 44100, maxFramesPerPage: 1, serial: 2
  }).encoder;
  const goodLeft = Float32Array.from({ length: 441 }, (_, i) => 0.3 * Math.sin(i / 8));
  let mismatchError = null;
  try {
    recoveryEncoder.encode([goodLeft, new Float32Array(440)]);
  } catch (error) {
    mismatchError = error;
  }
  check(!!mismatchError && /length mismatch/i.test(mismatchError.message),
    'direct encode() throws an explicit channel-length mismatch error');

  const framesBeforeEmpty = recoveryEncoder.totalInputFrames;
  const emptyPages = recoveryEncoder.encode([new Float32Array(0), new Float32Array(0)]);
  check(Array.isArray(emptyPages) && emptyPages.length === 0, 'empty message returns no pages');
  check(recoveryEncoder.totalInputFrames === framesBeforeEmpty, 'empty message does not advance cumulative input N');

  const recoveryPages = [recoveryEncoder.generateIdPage(), recoveryEncoder.generateCommentPage()];
  const validRecoveryPages = recoveryEncoder.encode([goodLeft, Float32Array.from(goodLeft, (x) => -0.5 * x)]);
  recoveryPages.push(...validRecoveryPages);
  recoveryPages.push(...recoveryEncoder.encodeFinalFrame());
  const recoveryParsed = parseOggPages(recoveryPages);
  const recoveryHead = readOpusHead(recoveryParsed);
  const recoveryLast = recoveryParsed[recoveryParsed.length - 1];
  // N here is only the valid 441-frame message (the rejected 441/440 pair and
  // the empty block counted nothing).
  check(recoveryLast.granule - recoveryHead.preSkip === playable48(441, 44100),
    'counts stay consistent after a rejected mismatched message (' + (recoveryLast.granule - recoveryHead.preSkip) + ' vs 480)');
  recoveryEncoder.destroy();

  // ---- Real worker entries from source ----
  await checkScriptProcessorEntry(check, packetResults[1]);
  checkAudioWorkletEntry(check, packetResults[2].packets);

  // ---- Resampler partial-consumption branch ----
  checkPartialResamplerConsumption(check);

  // ---- End-to-end real Recorder + ScriptProcessor production entry ----
  await checkRecorderProductionEntry(check);

  console.log('variable_quantum: all scenarios completed');
}

module.exports = { run };
