#!/usr/bin/env node
// Exhaustive framing-correctness check for StreamMessageReader.
//
// Feeds one and the same byte session through StreamMessageReader under every
// fragmentation pattern called out in the task (byte-by-byte, CR/LF split
// across chunks, multibyte UTF-8 split, interleaved empty chunks, many
// messages bundled in one chunk, synchronous back-to-back delivery) and
// asserts that the delivered message sequence is exactly the sequence
// obtained from a one-shot delivery. Also covers header parsing variants,
// exact error text, decode-error recovery/ordering, the partial-message
// event semantics and a real PassThrough transport.
//
// Run after `npx tsc -p tsconfig.json`:
//   node scripts/verify-framing.js
'use strict';

const assert = require('assert');
const path = require('path');
const { EventEmitter } = require('events');
const { PassThrough } = require('stream');
const jsonrpc = require(path.join(__dirname, '..', 'lib', 'node', 'main.js'));
const { StreamMessageReader, AbstractMessageBuffer, RAL } = jsonrpc;

let passed = 0;
let failed = 0;

async function test(name, fn) {
	try {
		await fn();
		passed++;
		console.log(`  ok - ${name}`);
	} catch (error) {
		failed++;
		console.error(`  FAIL - ${name}`);
		console.error(error && error.stack ? error.stack : error);
	}
}

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

function waitFor(predicate, timeout = 5000, interval = 5) {
	return new Promise((resolve, reject) => {
		const started = Date.now();
		(function poll() {
			let value;
			try {
				value = predicate();
			} catch (error) {
				reject(error);
				return;
			}
			if (value) {
				resolve(value);
			} else if (Date.now() - started > timeout) {
				reject(new Error(`waitFor timed out after ${timeout}ms`));
			} else {
				setTimeout(poll, interval);
			}
		})();
	});
}

function lcg(seed) {
	let state = seed >>> 0;
	return function next() {
		state = (Math.imul(state, 1103515245) + 12345) >>> 0;
		return state / 4294967296;
	};
}

function makeFrame(message, headerTemplate) {
	const body = Buffer.from(JSON.stringify(message), 'utf8');
	const template = headerTemplate || 'Content-Length: __LEN__\r\n\r\n';
	const header = template.replace('__LEN__', String(body.length));
	return {
		message,
		body,
		frame: Buffer.concat([Buffer.from(header, 'ascii'), body])
	};
}

function buildSession(messages, headerTemplates) {
	const frames = messages.map((message, index) => makeFrame(message, headerTemplates ? headerTemplates[index % headerTemplates.length] : undefined));
	const stream = Buffer.concat(frames.map((frame) => frame.frame));
	const ranges = [];
	let offset = 0;
	for (const frame of frames) {
		ranges.push({ start: offset, end: offset + frame.frame.length });
		offset += frame.frame.length;
	}
	return { messages, frames, stream, ranges };
}

function piecesFromCuts(stream, cuts) {
	const sorted = Array.from(cuts).filter((cut) => cut > 0 && cut < stream.length).sort((a, b) => a - b);
	const pieces = [];
	let previous = 0;
	for (const cut of sorted) {
		pieces.push(stream.subarray(previous, cut));
		previous = cut;
	}
	pieces.push(stream.subarray(previous));
	return pieces;
}

function fragFixed(stream, size) {
	const pieces = [];
	for (let i = 0; i < stream.length; i += size) {
		pieces.push(stream.subarray(i, Math.min(i + size, stream.length)));
	}
	return pieces;
}

function fragRange(stream, min, max, rnd) {
	const pieces = [];
	let i = 0;
	while (i < stream.length) {
		const size = Math.min(stream.length - i, min + Math.floor(rnd() * (max - min + 1)));
		pieces.push(stream.subarray(i, i + size));
		i += size;
	}
	return pieces;
}

function fragRangeWithEmpties(stream, min, max, rnd, emptyEvery) {
	const pieces = fragRange(stream, min, max, rnd);
	const result = [];
	pieces.forEach((piece, index) => {
		result.push(piece);
		if ((index + 1) % emptyEvery === 0) {
			result.push(Buffer.alloc(0));
		}
	});
	result.unshift(Buffer.alloc(0));
	result.push(Buffer.alloc(0));
	return result;
}

// Forces boundaries around every CR/LF in the header blocks.
function fragHeaderControls(stream, mode) {
	const cuts = new Set();
	for (let i = 0; i < stream.length; i++) {
		const byte = stream[i];
		if (byte === 13 /* CR */) {
			if (mode === 'isolate') {
				cuts.add(i);
				cuts.add(i + 1);
			} else if (stream[i + 1] === 10 /* LF */) {
				// Cut between CR and the following LF: CR ends one chunk, LF starts the next.
				cuts.add(i + 1);
			}
		} else if (byte === 10 /* LF */ && mode === 'isolate') {
			cuts.add(i);
			cuts.add(i + 1);
		}
	}
	// Extra small cuts so header lines themselves are also traversed piece by piece.
	for (let i = 0; i < stream.length; i += 4) {
		cuts.add(i);
	}
	return piecesFromCuts(stream, cuts);
}

// Forces a cut in the middle of every multi-byte UTF-8 sequence.
function fragUtf8Inside(stream, rnd) {
	const cuts = new Set();
	for (let i = 0; i < stream.length;) {
		const byte = stream[i];
		let length = 1;
		if (byte >= 0xf0) {
			length = 4;
		} else if (byte >= 0xe0) {
			length = 3;
		} else if (byte >= 0xc0) {
			length = 2;
		}
		if (length > 1 && i + length <= stream.length) {
			const innerOffset = 1 + Math.floor(rnd() * (length - 1));
			cuts.add(i + innerOffset);
		}
		i += length;
	}
	for (let i = 0; i < stream.length;) {
		i += 1 + Math.floor(rnd() * 6);
		cuts.add(i);
	}
	return piecesFromCuts(stream, cuts);
}

function fragTinyMix(stream, rnd) {
	const pieces = fragRange(stream, 1, 13, rnd);
	const result = [];
	for (const piece of pieces) {
		result.push(piece);
		if (rnd() < 0.35) {
			result.push(Buffer.alloc(0));
		}
	}
	return result;
}

function cleanupReader(reader) {
	try {
		if (reader.partialMessageTimer) {
			reader.partialMessageTimer.dispose();
		}
	} catch (_) {
		// ignore
	}
	try {
		reader.dispose();
	} catch (_) {
		// ignore
	}
}

// Drives a reader with the given pieces and resolves once `expected`
// messages have been delivered (or the watchdog fires).
function runReader(stream, pieces, options = {}) {
	const expected = options.expected === undefined ? 0 : options.expected;
	return new Promise((resolve, reject) => {
		const source = new EventEmitter();
		const reader = new StreamMessageReader(source);
		if (options.partialTimeout !== undefined) {
			reader.partialMessageTimeout = options.partialTimeout;
		}
		const state = { messages: [], errors: [], partials: [], closes: 0, reader, source };
		let settled = false;
		const watchdog = setTimeout(() => {
			if (settled) {
				return;
			}
			settled = true;
			cleanupReader(reader);
			reject(new Error(`watchdog: delivered ${state.messages.length}/${expected} messages; errors: ${state.errors.map((e) => e.message).join(' | ')}`));
		}, options.timeoutMs || 20000);

		reader.onError((error) => state.errors.push(error));
		reader.onClose(() => {
			state.closes++;
		});
		reader.onPartialMessage((info) => state.partials.push(info));
		reader.listen((message) => {
			state.messages.push(message);
			if (expected > 0 && state.messages.length === expected && !settled) {
				settled = true;
				clearTimeout(watchdog);
				cleanupReader(reader);
				resolve(state);
			}
		});

		if (options.emitMode === 'async') {
			let index = 0;
			const step = () => {
				if (index >= pieces.length) {
					return;
				}
				source.emit('data', pieces[index++]);
				setImmediate(step);
			};
			setImmediate(step);
		} else {
			for (const piece of pieces) {
				source.emit('data', piece);
			}
		}
	});
}

function assertSequence(actual, expected, label) {
	assert.strictEqual(actual.length, expected.length, `${label}: expected ${expected.length} messages, got ${actual.length}`);
	for (let i = 0; i < expected.length; i++) {
		assert.deepStrictEqual(actual[i], expected[i], `${label}: message #${i + 1} differs`);
	}
}

const richMessages = [
	{ jsonrpc: '2.0', id: 0, result: { capabilities: { completionProvider: { resolveProvider: true } }, note: '索引 → Index 😀' } },
	{ jsonrpc: '2.0', method: 'window/logMessage', params: { type: 3, message: 'indexing… 12% — Größe → ок (｡◕‿◕｡)' } },
	{ jsonrpc: '2.0', method: '$/progress', params: { token: 'idx-🔥', value: { kind: 'report', percentage: 50, note: 'line\tbreak\n"quote" \\ back' } } },
	{
		jsonrpc: '2.0',
		id: 1,
		result: {
			isIncomplete: false,
			items: Array.from({ length: 2500 }, (_, i) => ({
				label: `symbol_${i}`,
				kind: (i % 25) + 1,
				detail: i % 7 === 0 ? 'Größe → ок 😀' : (i % 11 === 0 ? `中文_符号_${i}` : 'fn()'),
				sortText: String(i).padStart(6, '0')
			}))
		}
	},
	{ jsonrpc: '2.0', id: 2, result: null }
];

async function main() {
	// ---------------------------------------------------------------------------
	// 1. Export surface and runtime buffer construction stay available.
	// ---------------------------------------------------------------------------
	await test('public exports and RAL buffer are present', () => {
		for (const name of ['StreamMessageReader', 'ReadableStreamMessageReader', 'AbstractMessageReader', 'AbstractMessageBuffer', 'StreamMessageWriter', 'WriteableStreamMessageWriter', 'createMessageConnection', 'RAL', 'Disposable', 'Emitter']) {
			assert.ok(jsonrpc[name] !== undefined, `export ${name} missing`);
		}
		assert.strictEqual(typeof StreamMessageReader, 'function');
		assert.ok(RAL().messageBuffer.create('utf-8') instanceof AbstractMessageBuffer);
	});

	// ---------------------------------------------------------------------------
	// 2. The rich session under every fragmentation strategy, sync delivery.
	// ---------------------------------------------------------------------------
	const session = buildSession(richMessages);
	const reference = await runReader(session.stream, [session.stream], { expected: richMessages.length });
	assertSequence(reference.messages, richMessages, 'one-shot reference');
	assert.strictEqual(reference.errors.length, 0, 'one-shot must not error');

	const strategies = [
		['one chunk (whole stream)', (s) => [s]],
		['fixed 1 byte (byte-by-byte)', (s) => fragFixed(s, 1)],
		['fixed 2 bytes', (s) => fragFixed(s, 2)],
		['fixed 3 bytes', (s) => fragFixed(s, 3)],
		['fixed 7 bytes', (s) => fragFixed(s, 7)],
		['fixed 13 bytes', (s) => fragFixed(s, 13)],
		['fixed 64 bytes', (s) => fragFixed(s, 64)],
		['random 20-70 seed 7', (s) => fragRange(s, 20, 70, lcg(7))],
		['random 20-70 seed 1', (s) => fragRange(s, 20, 70, lcg(1))],
		['random 20-70 seed 12345', (s) => fragRange(s, 20, 70, lcg(12345))],
		['random 1-96 seed 99', (s) => fragRange(s, 1, 96, lcg(99))],
		['random 1-5 seed 3', (s) => fragRange(s, 1, 5, lcg(3))],
		['CR/LF isolated in own chunks', (s) => fragHeaderControls(s, 'isolate')],
		['CR and LF split across two chunks', (s) => fragHeaderControls(s, 'crlf')],
		['cut inside every multibyte UTF-8 char', (s) => fragUtf8Inside(s, lcg(42))],
		['tiny random mix with empty chunks', (s) => fragTinyMix(s, lcg(2024))],
		['32-96 pieces plus interleaved empties', (s) => fragRangeWithEmpties(s, 32, 96, lcg(7), 3)],
		['empty chunks only around 20-70 pieces', (s) => fragRangeWithEmpties(s, 20, 70, lcg(11), 1)],
		['one chunk per message', (_s, ranges) => ranges.map((r) => session.stream.subarray(r.start, r.end))],
		['two messages per chunk', (_s, ranges) => {
			const pieces = [];
			for (let i = 0; i < ranges.length; i += 2) {
				const end = ranges[Math.min(i + 1, ranges.length - 1)].end;
				pieces.push(session.stream.subarray(ranges[i].start, end));
			}
			return pieces;
		}],
		['all messages bundled in one chunk', (s) => [s]]
	];

	for (const [label, buildPieces] of strategies) {
		await test(`framing: ${label}`, async () => {
			const pieces = buildPieces(session.stream, session.ranges);
			const state = await runReader(session.stream, pieces, { expected: richMessages.length });
			assertSequence(state.messages, richMessages, label);
			assert.strictEqual(state.errors.length, 0, `unexpected errors: ${state.errors.map((e) => e.message).join(' | ')}`);
		});
	}

	// A subset delivered across event-loop turns (like a real socket).
	for (const [label, buildPieces] of [
		['async ticks: random 20-70', (s) => fragRange(s, 20, 70, lcg(7))],
		['async ticks: UTF-8 split', (s) => fragUtf8Inside(s, lcg(42))],
		['async ticks: tiny mix + empties', (s) => fragTinyMix(s, lcg(2024))]
	]) {
		await test(`framing: ${label}`, async () => {
			const pieces = buildPieces(session.stream);
			const state = await runReader(session.stream, pieces, { expected: richMessages.length, emitMode: 'async', timeoutMs: 30000 });
			assertSequence(state.messages, richMessages, label);
			assert.strictEqual(state.errors.length, 0);
		});
	}

	// ---------------------------------------------------------------------------
	// 3. Header parsing rules / casings / extra headers / whitespace.
	// ---------------------------------------------------------------------------
	const headerMessages = [
		{ jsonrpc: '2.0', id: 'a', result: { ok: true } },
		{ jsonrpc: '2.0', method: 'n', params: { text: 'é 😀' } },
		{ jsonrpc: '2.0', id: 'b', result: [1, 2, { y: 'z' }] }
	];
	const headerTemplates = [
		'Content-Length: __LEN__\r\n\r\n',
		'content-length: __LEN__\r\n\r\n',
		'CONTENT-LENGTH: __LEN__\r\n\r\n',
		'Content-Length: __LEN__\r\nContent-Type: application/json; charset=utf-8\r\n\r\n',
		'Content-Length:  __LEN__  \r\nX-Test: a:b:c\r\n\r\n',
		'Content-Length:\t__LEN__\r\n\r\n'
	];
	const headerSession = buildSession(headerMessages, headerTemplates);
	for (const [label, pieces] of [
		['headers: one-shot', [headerSession.stream]],
		['headers: random 1-11 splits', fragRange(headerSession.stream, 1, 11, lcg(5))],
		['headers: byte-by-byte', fragFixed(headerSession.stream, 1)],
		['headers: CR/LF split', fragHeaderControls(headerSession.stream, 'crlf')]
	]) {
		await test(label, async () => {
			const state = await runReader(headerSession.stream, pieces, { expected: headerMessages.length });
			assertSequence(state.messages, headerMessages, label);
			assert.strictEqual(state.errors.length, 0, state.errors.map((e) => e.stack).join('\n'));
		});
	}

	// ---------------------------------------------------------------------------
	// 4. Error text and event semantics must remain exactly as before.
	// ---------------------------------------------------------------------------
	await test('missing Content-Length reports the exact legacy error', async () => {
		const source = new EventEmitter();
		const reader = new StreamMessageReader(source);
		const errors = [];
		reader.onError((e) => errors.push(e));
		reader.listen(() => {});
		const raw = Buffer.from('X-Foo: bar\r\n\r\n{}', 'ascii');
		for (const piece of fragFixed(raw, 1)) {
			source.emit('data', piece);
		}
		await sleep(20);
		assert.strictEqual(errors.length, 1);
		assert.strictEqual(errors[0].message, 'Header must provide a Content-Length property.\n{"x-foo":"bar"}');
		cleanupReader(reader);
	});

	await test('non-numeric Content-Length reports the exact legacy error', async () => {
		const source = new EventEmitter();
		const reader = new StreamMessageReader(source);
		const errors = [];
		reader.onError((e) => errors.push(e));
		reader.listen(() => {});
		source.emit('data', Buffer.from('Content-Length: abc\r\n\r\n{}', 'ascii'));
		await sleep(20);
		assert.strictEqual(errors.length, 1);
		assert.strictEqual(errors[0].message, 'Content-Length value must be a number. Got abc');
		cleanupReader(reader);
	});

	for (const [value, expected] of [
		['-1', 'Content-Length value must be a non-negative safe integer. Got -1'],
		['1.5', 'Content-Length value must be a non-negative safe integer. Got 1.5'],
		['99999999999999999999999', 'Content-Length value must be a non-negative safe integer. Got 99999999999999999999999'],
		['+3', 'Content-Length value must be a non-negative safe integer. Got +3']
	]) {
		await test(`invalid Content-Length ${value} reports the exact legacy error`, async () => {
			const source = new EventEmitter();
			const reader = new StreamMessageReader(source);
			const errors = [];
			reader.onError((e) => errors.push(e));
			reader.listen(() => {});
			source.emit('data', Buffer.from(`Content-Length: ${value}\r\n\r\n`, 'ascii'));
			await sleep(20);
			assert.strictEqual(errors.length, 1, `expected one error, got ${errors.map((e) => e.message)}`);
			assert.strictEqual(errors[0].message, expected);
			cleanupReader(reader);
		});
	}

	await test('header line without colon reports the exact legacy error', async () => {
		const source = new EventEmitter();
		const reader = new StreamMessageReader(source);
		const errors = [];
		reader.onError((e) => errors.push(e));
		reader.listen(() => {});
		const raw = Buffer.from('Content-Length: 2\r\nBadHeaderLine\r\n\r\n{}', 'ascii');
		for (const piece of fragRange(raw, 1, 3, lcg(2))) {
			source.emit('data', piece);
		}
		await sleep(20);
		assert.strictEqual(errors.length, 1);
		assert.strictEqual(errors[0].message, "Message header must separate key and value using ':'\nBadHeaderLine");
		cleanupReader(reader);
	});

	await test('malformed JSON body errors but the following message is still delivered in order', async () => {
		const badBody = Buffer.from('{not valid json', 'utf8');
		const badFrame = Buffer.concat([Buffer.from(`Content-Length: ${badBody.length}\r\n\r\n`, 'ascii'), badBody]);
		const good = { jsonrpc: '2.0', id: 9, result: { afterError: true, text: '😀' } };
		const goodFrame = makeFrame(good).frame;
		const stream = Buffer.concat([badFrame, goodFrame]);
		const pieces = fragRange(stream, 7, 23, lcg(2024));
		const state = await runReader(stream, pieces, { expected: 1, timeoutMs: 10000 });
		await waitFor(() => state.errors.length >= 1, 3000);
		assert.strictEqual(state.messages.length, 1);
		assert.deepStrictEqual(state.messages[0], good);
		assert.strictEqual(state.errors.length, 1);
		assert.ok(state.errors[0] instanceof SyntaxError, `expected SyntaxError, got ${state.errors[0]}`);
	});

	await test('onError and onClose events from the source are forwarded', async () => {
		const source = new EventEmitter();
		const reader = new StreamMessageReader(source);
		const errors = [];
		const closes = [];
		reader.onError((e) => errors.push(e));
		reader.onClose(() => closes.push(1));
		reader.listen(() => {});
		source.emit('error', new Error('transport boom'));
		source.emit('close');
		assert.strictEqual(errors.length, 1);
		assert.strictEqual(errors[0].message, 'transport boom');
		assert.strictEqual(closes.length, 1);
		cleanupReader(reader);
	});

	// ---------------------------------------------------------------------------
	// 5. Partial-message waiting notifications keep their meaning.
	// ---------------------------------------------------------------------------
	await test('onPartialMessage fires with token/timeout, repeats while waiting and stops after completion', async () => {
		const message = { jsonrpc: '2.0', id: 7, result: 'partial-ok-😀' };
		const { frame } = makeFrame(message);
		const cut = Math.floor(frame.length / 2);
		const first = frame.subarray(0, cut);
		const rest = frame.subarray(cut);

		const source = new EventEmitter();
		const reader = new StreamMessageReader(source);
		reader.partialMessageTimeout = 50;
		const partials = [];
		const messagesOut = [];
		reader.onPartialMessage((info) => partials.push(info));
		reader.listen((msg) => messagesOut.push(msg));

		source.emit('data', first);
		await sleep(180);
		assert.ok(partials.length >= 1, 'expected at least one partial-message notification');
		assert.deepStrictEqual(partials[0], { messageToken: 0, waitingTime: 50 });
		const countWhileWaiting = partials.length;

		source.emit('data', rest);
		await waitFor(() => messagesOut.length === 1, 5000);
		assert.deepStrictEqual(messagesOut[0], message);
		await sleep(150);
		assert.strictEqual(partials.length, countWhileWaiting, 'partial notifications must stop once the message completes');
		cleanupReader(reader);
	});

	await test('partial timer is a sliding debounce reset by each arriving chunk', async () => {
		const longText = 'x'.repeat(260) + '😀';
		const message = { jsonrpc: '2.0', id: 8, result: longText };
		const { frame } = makeFrame(message);
		const headerEnd = frame.indexOf(10 /* LF */, frame.indexOf(13 /* CR */)) + 1; // end of header block not needed; use header length
		const headerBlockEnd = frame.indexOf('\r\n\r\n') + 4;
		const source = new EventEmitter();
		const reader = new StreamMessageReader(source);
		reader.partialMessageTimeout = 60;
		const partials = [];
		const messagesOut = [];
		reader.onPartialMessage((info) => partials.push(info));
		reader.listen((msg) => messagesOut.push(msg));

		// Header + first body byte: starts the partial wait.
		source.emit('data', frame.subarray(0, headerBlockEnd + 1));
		// Keep a trickle of one body byte every 25ms for ~200ms; the 60ms
		// debounce must keep getting reset, so no notification may fire.
		const bodyStart = headerBlockEnd + 1;
		let pos = bodyStart;
		for (let step = 0; step < 8; step++) {
			await sleep(25);
			source.emit('data', frame.subarray(pos, pos + 1));
			pos += 1;
		}
		await sleep(10);
		assert.strictEqual(partials.length, 0, 'no partial event while chunks keep arriving within the timeout window');

		// Pause: the debounce expires and a notification is raised.
		await waitFor(() => partials.length >= 1, 2000);
		assert.deepStrictEqual(partials[0], { messageToken: 0, waitingTime: 60 });

		// Deliver the remainder; the message must arrive intact.
		source.emit('data', frame.subarray(pos));
		await waitFor(() => messagesOut.length === 1, 5000);
		assert.deepStrictEqual(messagesOut[0], message);
		cleanupReader(reader);
	});

	// ---------------------------------------------------------------------------
	// 6. A real Node stream (PassThrough) through the RAL stream wrapper.
	// ---------------------------------------------------------------------------
	await test('real PassThrough transport delivers the fragmented session', async () => {
		const transportSession = buildSession(richMessages.slice(0, 4));
		const pieces = fragRange(transportSession.stream, 20, 70, lcg(7));
		const passThrough = new PassThrough();
		const reader = new StreamMessageReader(passThrough);
		const messagesOut = [];
		const errors = [];
		reader.onError((e) => errors.push(e));
		reader.listen((msg) => messagesOut.push(msg));
		for (const piece of pieces) {
			passThrough.write(piece);
		}
		passThrough.end();
		await waitFor(() => messagesOut.length === transportSession.messages.length, 15000);
		assertSequence(messagesOut, transportSession.messages, 'PassThrough');
		assert.strictEqual(errors.length, 0, errors.map((e) => e.stack).join('\n'));
		cleanupReader(reader);
	});

	// ---------------------------------------------------------------------------
	// 7. Random differential fuzz: many small random sessions/fragmentations.
	// ---------------------------------------------------------------------------
	await test('random differential fuzz across generated sessions', async () => {
		const rnd = lcg(20261212);
		const unicodePool = ['a', '中', 'Русский', '😀', '→', 'Größe', '𝄞', '\n', '\t', '"', '\\'];
		for (let iteration = 0; iteration < 24; iteration++) {
			const count = 1 + Math.floor(rnd() * 8);
			const messages = [];
			for (let i = 0; i < count; i++) {
				const items = Array.from({ length: Math.floor(rnd() * 300) }, (_, j) => ({
					k: j,
					text: unicodePool[Math.floor(rnd() * unicodePool.length)].repeat(1 + Math.floor(rnd() * 4))
				}));
				const message = { jsonrpc: '2.0', id: i, result: { items, n: rnd(), flag: rnd() < 0.5 } };
				if (rnd() < 0.5) {
					message.method = `m/${i}`;
				}
				messages.push(message);
			}
			const fuzzSession = buildSession(messages);
			const referenceState = await runReader(fuzzSession.stream, [fuzzSession.stream], { expected: count });
			assertSequence(referenceState.messages, messages, `fuzz#${iteration} one-shot`);

			const strategyRoll = rnd();
			let pieces;
			if (strategyRoll < 0.33) {
				pieces = fragRange(fuzzSession.stream, 1, 40, rnd);
			} else if (strategyRoll < 0.66) {
				pieces = fragUtf8Inside(fuzzSession.stream, rnd);
			} else {
				pieces = fragTinyMix(fuzzSession.stream, rnd);
			}
			const fragmented = await runReader(fuzzSession.stream, pieces, { expected: count, timeoutMs: 15000 });
			assertSequence(fragmented.messages, messages, `fuzz#${iteration} fragmented`);
			assert.strictEqual(fragmented.errors.length, 0, `fuzz#${iteration} errors: ${fragmented.errors.map((e) => e.message).join(' | ')}`);
		}
	});

	console.log(`\n${passed} passed, ${failed} failed`);
	process.exit(failed === 0 ? 0 : 1);
}

main().catch((error) => {
	console.error('harness crashed:', error);
	process.exit(2);
});
