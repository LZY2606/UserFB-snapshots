// End-to-end demonstration of boundary handoff on top of a streamed Suspense
// tree. Three scopes are streamed into one DOM root:
//   1. "waiting"  - still showing its fallback while the server works
//   2. "ready"    - server content landed, the client takes it over and the
//                   resulting button/input are immediately interactive
//   3. "client"   - the server abandons the scope and the client rebuilds it
//
// Run with:
//   node --loader ./task_support/loader.mjs examples/handoff.mjs

import { h } from 'preact';
import { Suspense } from 'preact/compat';
import { renderToReadableStream } from '../src/stream.js';
import { createBoundaryHandoff } from '../src/handoff.js';
import { browser, deferred, tick } from '../task_support/browser.mjs';

function gate(name) {
	const d = deferred();
	let ready = false;
	function Child() {
		if (!ready) throw d.promise;
		return h('button', { 'data-name': name }, name + ': server content');
	}
	return {
		vnode: h(
			Suspense,
			{ fallback: h('button', { 'data-name': name }, name + ': waiting…') },
			h(Child)
		),
		resolve() {
			ready = true;
			d.resolve();
		},
		reject: d.reject
	};
}

const waiting = gate('waiting');
const ready = gate('ready');
const clientScope = gate('client');

const chunks = [];
const errors = [];
const stream = renderToReadableStream(
	h('section', null, waiting.vnode, ready.vnode, clientScope.vnode),
	{
		boundaryHandoff: true,
		onError: error => errors.push(error)
	}
);
const done = (async () => {
	for await (const chunk of stream) {
		chunks.push(new TextDecoder().decode(chunk));
	}
	await stream.allReady;
})();

await tick();

// The browser receives chunks as they arrive; frames are flushed manually.
const b = browser();
b.window.requestAnimationFrame = cb => (b.frames.push(cb), b.frames.length);
let seen = 0;
const appendNew = () => {
	for (const chunk of chunks.slice(seen)) b.append(chunk);
	seen = chunks.length;
};
appendNew();

// Find the first element matching a selector strictly inside a marker range.
function elementInRange(start, end, selector) {
	let node = start.nextSibling;
	while (node && node !== end) {
		if (node.nodeType === 1 && node.matches && node.matches(selector)) {
			return node;
		}
		if (node.nodeType === 1) {
			const found = node.querySelector(selector);
			if (found) return found;
		}
		node = node.nextSibling;
	}
	return null;
}

const handoff = createBoundaryHandoff(b.root, {
	onError: (error, id) => console.log(`  ! prepare failed for ${id}:`, error.message),
	prepare({ id, mode, start, end, signal }) {
		// Simulate loading the component code, then install listeners locally.
		console.log(
			`  > prepare ${id} (mode=${mode}) range=`,
			JSON.stringify(start.data),
			'→',
			JSON.stringify(end.data)
		);
		return new Promise(resolve => {
			if (signal.aborted) return;
			setTimeout(() => {
				resolve({
					commit() {
						const button = elementInRange(start, end, '[data-name]');
						button.dataset.hydrated = mode;
						button.addEventListener('click', () => {
							button.dataset.clicks = String(
								Number(button.dataset.clicks || 0) + 1
							);
						});
					},
					dispose() {
						const button = elementInRange(start, end, '[data-name]');
						if (button) button.replaceWith(button.cloneNode(true));
					}
				});
			}, 5);
		});
	}
});

function label(state) {
	return handoff
		.snapshot()
		.map(entry => `${entry.id}:${entry.state}${entry.preparing ? '*' : ''}`)
		.join('  ');
}

console.log('1) shell streamed, one waiting fallback is not finished content:');
console.log('  ', label());
// DOM order matches the three gates: waiting, ready, client.
const [waitingId, readyId, clientId] = handoff.snapshot().map(entry => entry.id);

// The "ready" scope resolves on the server and gets backfilled on a frame.
ready.resolve();
await tick();
appendNew();
console.log('2) replacement arrived but the frame has not run yet:');
console.log('  ', label());
b.flushFrames();
console.log('   after the frame, the server content really replaced the fallback:');
console.log('  ', label());

// Take the server scope over: its button is interactive immediately after.
const tookOver = await handoff.activate(readyId);
const readyButton = b.root.querySelector('[data-name="ready"]');
readyButton.dispatchEvent(new b.window.Event('click', { bubbles: true }));
readyButton.dispatchEvent(new b.window.Event('click', { bubbles: true }));
console.log('3) server scope handed off (activated=' + tookOver + '):');
console.log('  ', label());
console.log('   ready button clicks handled locally:', readyButton.dataset.clicks);

// The server gives up on the client scope; the waiting scope stays pending and
// the owned scope is untouched.
clientScope.reject(new Error('server abandoned this scope'));
await tick();
appendNew();
console.log('4) the abandoned scope is explicitly client, its siblings are intact:');
console.log('  ', label(), '| reported errors:', errors.length);

const rebuilt = await handoff.activate(clientId);
console.log('5) client rebuilt the abandoned scope (activated=' + rebuilt + '):');
console.log('  ', label());

const clientButton = b.root.querySelector('[data-name="client"]');
clientButton.dispatchEvent(new b.window.Event('click', { bubbles: true }));
console.log(
	'   rebuilt button handles clicks:',
	clientButton.dataset.clicks,
	'and is marked mode=' + clientButton.dataset.hydrated
);

// Let the still-waiting scope finish so the stream closes cleanly, then tear
// the bridge down.
waiting.resolve();
await done;
handoff.disconnect();
console.log('6) after disconnect every scope is revoked:');
console.log('  ', handoff.snapshot().map(entry => entry.id + ':' + entry.state).join('  '));
void waitingId;
