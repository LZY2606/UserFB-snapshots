#!/usr/bin/env node
// Replays a synthetic language-server session through StreamMessageReader.
//   node scripts/lsp-replay.js [--items N] [--min BYTES] [--max BYTES] [--seed S]
// The session is: initialize result, a few notifications, one large
// completion response with N items, and a shutdown response. The byte stream
// is cut into pieces of random size in [min, max] and emitted back to back,
// the way a socket or pipe hands over data that has piled up.
'use strict';
const path = require('path');
const { EventEmitter } = require('events');
const { StreamMessageReader } = require(path.join(__dirname, '..', 'lib', 'node', 'main.js'));

const args = process.argv.slice(2);
function opt(name, def) {
	const i = args.indexOf('--' + name);
	return i >= 0 ? Number(args[i + 1]) : def;
}
const items = opt('items', 20000);
const min = opt('min', 32);
const max = opt('max', 96);
let seed = opt('seed', 7) >>> 0;
function rnd() { seed = (seed * 1103515245 + 12345) >>> 0; return seed / 4294967296; }

function frame(obj) {
	const body = Buffer.from(JSON.stringify(obj), 'utf8');
	return Buffer.concat([Buffer.from(`Content-Length: ${body.length}\r\n\r\n`, 'ascii'), body]);
}

const messages = [
	{ jsonrpc: '2.0', id: 0, result: { capabilities: { completionProvider: { resolveProvider: true } } } },
	{ jsonrpc: '2.0', method: 'window/logMessage', params: { type: 3, message: 'indexing… 12%' } },
	{ jsonrpc: '2.0', method: '$/progress', params: { token: 'idx', value: { kind: 'report', percentage: 50 } } },
	{ jsonrpc: '2.0', id: 1, result: { isIncomplete: false, items: Array.from({ length: items }, (_, i) => ({ label: `symbol_${i}`, kind: (i % 25) + 1, detail: i % 7 === 0 ? 'Größe → ок' : 'fn()', sortText: String(i).padStart(6, '0') })) } },
	{ jsonrpc: '2.0', id: 2, result: null },
];
const stream = Buffer.concat(messages.map(frame));
const pieces = [];
for (let i = 0; i < stream.length;) {
	const n = min + Math.floor(rnd() * (max - min + 1));
	pieces.push(stream.subarray(i, i + n));
	i += n;
}

const source = new EventEmitter();
const reader = new StreamMessageReader(source);
let received = 0;
const start = process.hrtime.bigint();
reader.onError((e) => { console.error('reader error:', e.message); process.exit(1); });
reader.listen((msg) => {
	received++;
	if (received === messages.length) {
		const ms = Number(process.hrtime.bigint() - start) / 1e6;
		const big = JSON.stringify(msg) === JSON.stringify(messages[messages.length - 1]);
		console.log(`messages=${received}/${messages.length} bytes=${stream.length} pieces=${pieces.length} last_ok=${big} ms=${ms.toFixed(1)} MB/s=${(stream.length / 1e6 / (ms / 1e3)).toFixed(1)}`);
		process.exit(0);
	}
});
for (const p of pieces) {
	source.emit('data', p);
}
