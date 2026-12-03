import { h } from 'preact';
import { Suspense } from 'preact/compat';
import { Writable } from 'node:stream';
import { renderToReadableStream } from '../src/stream.js';
import { renderToPipeableStream } from '../src/stream-node.js';
import { createBoundaryHandoff } from '../src/handoff.js';
import { browser, deferred, tick } from '../task_support/browser.mjs';
import { scenario } from '../task_support/check.mjs';

/** A Suspense boundary whose single child waits on a manually released gate. */
function gate(name) {
	const d = deferred();
	let ready = false;
	function Child() {
		if (!ready) throw d.promise;
		return h('button', { 'data-name': name }, name + ':42');
	}
	return {
		vnode: h(
			Suspense,
			{ fallback: h('button', { 'data-name': name }, name + ':wait') },
			h(Child)
		),
		resolve() {
			ready = true;
			d.resolve();
		},
		reject: d.reject
	};
}

/**
 * An outer boundary whose body suspends; while it is pending its fallback
 * carries the given child boundaries, so the children are DOM descendants of
 * the pending outer scope.
 */
function outerGate(name, fallbackChildren) {
	const d = deferred();
	let ready = false;
	function Body() {
		if (!ready) throw d.promise;
		return h('b', { 'data-name': name }, name + ':42');
	}
	return {
		vnode: h(
			Suspense,
			{
				fallback: h('div', { 'data-name': name + '-fb' }, fallbackChildren)
			},
			h(Body)
		),
		resolve() {
			ready = true;
			d.resolve();
		},
		reject: d.reject
	};
}

/** An outer boundary that, once it resolves, renders an inner Suspense scope. */
function nestedGates(outerName, innerName) {
	const outerD = deferred();
	let outerReady = false;
	const innerD = deferred();
	let innerReady = false;
	function InnerBody() {
		if (!innerReady) throw innerD.promise;
		return h('b', { 'data-name': innerName }, innerName + ':42');
	}
	function OuterBody() {
		if (!outerReady) throw outerD.promise;
		return h(
			'div',
			{ 'data-name': outerName },
			h(
				Suspense,
				{ fallback: h('i', null, innerName + ':wait') },
				h(InnerBody)
			)
		);
	}
	return {
		vnode: h(
			Suspense,
			{ fallback: h('i', null, outerName + ':wait') },
			h(OuterBody)
		),
		resolveOuter() {
			outerReady = true;
			outerD.resolve();
		},
		resolveInner() {
			innerReady = true;
			innerD.resolve();
		}
	};
}

/**
 * Stream a tree through either entry point with boundaryHandoff enabled and
 * feed chunks into a controllable linkedom browser with a manual frame queue.
 */
async function harness(kind, tree) {
	const chunks = [];
	const errors = [];
	let abort;
	let done;
	if (kind === 'web') {
		const controller = new AbortController();
		const stream = renderToReadableStream(tree, {
			boundaryHandoff: true,
			signal: controller.signal,
			onError: error => errors.push(error)
		});
		abort = reason => controller.abort(reason);
		done = (async () => {
			for await (const chunk of stream) {
				chunks.push(new TextDecoder().decode(chunk));
			}
			await stream.allReady;
		})();
	} else {
		const completion = deferred();
		const target = new Writable({
			write(bytes, encoding, next) {
				chunks.push(bytes.toString());
				next();
			}
		});
		target.on('finish', completion.resolve);
		target.on('error', completion.reject);
		const stream = renderToPipeableStream(tree, {
			boundaryHandoff: true,
			onError: error => errors.push(error)
		});
		stream.pipe(target);
		abort = reason => stream.abort(reason);
		done = completion.promise;
	}

	const b = browser();
	b.window.requestAnimationFrame = cb => (b.frames.push(cb), b.frames.length);
	let seen = 0;
	const appendNew = () => {
		for (const chunk of chunks.slice(seen)) b.append(chunk);
		seen = chunks.length;
	};
	// Backfill frames are scheduled when a bridge observes the parked islands,
	// so let the most recently created bridge re-scan before frames run.
	let activeBridge = null;
	const flush = () => {
		if (activeBridge) activeBridge.snapshot();
		b.flushFrames();
	};
	await tick();
	appendNew();
	const makeBridge = options => {
		activeBridge = createBoundaryHandoff(b.root, {
			prepare: () =>
				Promise.resolve({ commit() {}, dispose() {} }),
			onError: () => {},
			...options
		});
		return activeBridge;
	};
	return { b, chunks, errors, appendNew, flush, abort, done, makeBridge, tick };
}

/** Collect comment nodes under root without relying on iterator spread. */
function comments(root) {
	const walker = root.ownerDocument.createTreeWalker(root, 128);
	const out = [];
	let node;
	while ((node = walker.nextNode())) out.push(node);
	return out;
}

const KINDS = ['web', 'node'];

scenario('states', async assert => {
	for (const kind of KINDS) {
		const sync = h(
			Suspense,
			{ fallback: 'sf' },
			h('button', { 'data-name': 'sync' }, 'sync:42')
		);
		const slow = gate('slow');
		const doomed = gate('doomed');
		const env = await harness(
			kind,
			h('section', null, sync, slow.vnode, doomed.vnode)
		);
		const bridge = env.makeBridge();
		const shell = bridge.snapshot();
		assert.equal(shell.length, 3, `${kind}: three boundaries known`);
		const ids = shell.map(entry => entry.id);
		assert.equal(new Set(ids).size, 3, `${kind}: ids are unique`);
		assert.ok(
			ids.every(id => typeof id === 'string' && id.length > 0),
			`${kind}: ids are stable strings`
		);
		assert.equal(shell[0].state, 'server', `${kind}: sync success is directly server`);
		assert.equal(shell[0].parentId, null, `${kind}: top level has no parent`);
		assert.equal(
			shell.filter(entry => entry.state === 'pending').length,
			2,
			`${kind}: the two gates start pending`
		);
		// The fallback is rendered, but it must not read as completed content.
		assert.equal(
			env.b.root.querySelector('[data-name="slow"]').textContent,
			'slow:wait'
		);
		// Real comment markers, with no extra wrapper element.
		const section = env.b.root.querySelector('section');
		const markerTexts = comments(section).map(node => node.data);
		assert.ok(markerTexts.includes('$h:' + ids[0]), `${kind}: server marker`);
		assert.ok(markerTexts.includes('$h?:' + ids[1]), `${kind}: pending marker`);
		assert.equal(
			section.querySelector('div'),
			null,
			`${kind}: no visible wrapper element is added`
		);

		slow.resolve();
		await env.tick();
		env.appendNew();
		assert.equal(
			bridge.snapshot().find(entry => entry.id === ids[1]).state,
			'pending',
			`${kind}: island arrival before the frame is still pending`
		);
		assert.equal(env.b.frames.length > 0, true, `${kind}: a backfill frame is queued`);
		env.flush();
		assert.equal(
			bridge.snapshot().find(entry => entry.id === ids[1]).state,
			'server',
			`${kind}: server only after the real replacement lands`
		);
		assert.equal(
			env.b.root.querySelector('[data-name="slow"]').textContent,
			'slow:42'
		);

		const failure = new Error('local boom ' + kind);
		doomed.reject(failure);
		await env.done;
		env.appendNew();
		const last = bridge.snapshot().find(entry => entry.id === ids[2]);
		assert.equal(last.state, 'client', `${kind}: server abandonment is client`);
		assert.equal(env.errors.length, 1);
		assert.equal(env.errors[0], failure, `${kind}: error is reported`);
		assert.equal(
			env.b.root.querySelector('[data-name="doomed"]').textContent,
			'doomed:wait',
			`${kind}: the fallback stays in the client range`
		);
	}
});

scenario('late-attach', async assert => {
	for (const kind of KINDS) {
		const nested = nestedGates('outer', 'inner');
		const sibling = gate('sibling');
		const env = await harness(
			kind,
			h('section', null, nested.vnode, sibling.vnode)
		);
		// Finish the whole stream before any bridge exists.
		nested.resolveOuter();
		await env.tick();
		nested.resolveInner();
		sibling.resolve();
		await env.done;
		env.appendNew();
		// No bridge has queued frames yet, so flushing changes nothing.
		const beforeFrames = comments(env.b.root).map(node => node.data);
		env.flush();
		assert.deepEqual(
			comments(env.b.root).map(node => node.data),
			beforeFrames,
			`${kind}: nothing moves before the bridge is attached`
		);
		assert.ok(
			env.b.root.querySelector('preact-handoff') !== null,
			`${kind}: backfill islands are still parked`
		);

		const bridge = env.makeBridge();
		env.flush();
		const snapshot = bridge.snapshot();
		assert.equal(snapshot.length, 3, `${kind}: all ranges recovered from DOM`);
		assert.ok(
			snapshot.every(entry => entry.state === 'server'),
			`${kind}: recovered ranges are server`
		);
		const outerEntry = snapshot.find(
			entry =>
				entry.parentId === null &&
				snapshot.some(child => child.parentId === entry.id)
		);
		const innerEntry = snapshot.find(
			entry => entry.parentId === outerEntry.id
		);
		assert.ok(innerEntry, `${kind}: parent/child relation reconstructed`);
		assert.ok(snapshot.indexOf(outerEntry) < snapshot.indexOf(innerEntry));
		assert.equal(
			env.b.root.querySelector('[data-name="inner"]').textContent,
			'inner:42'
		);

		// Ownership is persisted through the marker in the DOM, so a second
		// bridge instance reads it back.
		assert.equal(await bridge.activate(outerEntry.id), true);
		const second = env.makeBridge();
		assert.equal(
			second.snapshot().find(entry => entry.id === outerEntry.id).state,
			'owned',
			`${kind}: owned state survives a fresh bridge`
		);

		// A removed, historically known id can never be revived by same-id nodes.
		const targetId = innerEntry.id;
		const start = comments(env.b.root).find(
			node => node.data === '$h:' + targetId
		);
		const end = comments(env.b.root).find(
			node => node.data === '/$h:' + targetId
		);
		const parent = start.parentNode;
		let node = start;
		while (node && node !== end) {
			const next = node.nextSibling;
			node.remove();
			node = next;
		}
		end.remove();
		assert.equal(
			bridge.snapshot().find(entry => entry.id === targetId).state,
			'removed',
			`${kind}: disappearance is detected from the DOM`
		);
		parent.append(env.b.document.createComment('$h:' + targetId));
		parent.append(env.b.document.createComment('/$h:' + targetId));
		const reloaded = bridge.snapshot().filter(entry => entry.id === targetId);
		assert.equal(reloaded.length, 1, `${kind}: the record is not duplicated`);
		assert.equal(reloaded[0].state, 'removed', `${kind}: same-id nodes do not revive it`);
	}
});

scenario('handoff', async assert => {
	for (const kind of KINDS) {
		const ready = gate('ready');
		const waiting = gate('waiting');
		const flaky = gate('flaky');
		const env = await harness(
			kind,
			h('section', null, ready.vnode, waiting.vnode, flaky.vnode)
		);
		const [readyId, waitingId, flakyId] = env
			.makeBridge()
			.snapshot()
			.map(entry => entry.id);

		const prepareCalls = [];
		const deferreds = new Map();
		const reported = [];
		const bridge = env.makeBridge({
			onError: (error, id) => reported.push({ error, id }),
			prepare: details => {
				prepareCalls.push(details);
				const d = deferred();
				deferreds.set(details.id, d);
				return d.promise;
			}
		});

		assert.equal(await bridge.activate('unknown-id'), false);
		assert.equal(await bridge.activate(waitingId), false, 'pending cannot activate');
		assert.equal(prepareCalls.length, 0, 'prepare is never called for pending');

		ready.resolve();
		await env.tick();
		env.appendNew();
		assert.equal(await bridge.activate(readyId), false, 'still pending pre-frame');
		assert.equal(prepareCalls.length, 0);
		env.flush();

		const first = bridge.activate(readyId);
		const second = bridge.activate(readyId);
		assert.equal(prepareCalls.length, 1, 'concurrent calls share one prepare');
		const details = prepareCalls[0];
		assert.equal(details.id, readyId);
		assert.equal(details.mode, 'server');
		assert.ok(details.signal instanceof AbortSignal);
		assert.equal(details.start.nodeType, 8, 'start is a real comment node');
		assert.equal(details.end.nodeType, 8, 'end is a real comment node');
		assert.equal(details.start.data, '$h:' + readyId);
		assert.equal(details.end.data, '/$h:' + readyId);

		const clicks = { count: 0 };
		const inputs = { count: 0 };
		deferreds.get(readyId).resolve({
			commit() {
				const button = env.b.root.querySelector('[data-name="ready"]');
				button.addEventListener('click', () => clicks.count++);
				const input = env.b.document.createElement('input');
				input.setAttribute('data-name', 'ready-input');
				input.addEventListener('input', () => inputs.count++);
				button.after(input);
			},
			dispose() {
				const button = env.b.root.querySelector('[data-name="ready"]');
				button.replaceWith(button.cloneNode(true));
				const input = env.b.root.querySelector('[data-name="ready-input"]');
				if (input) input.remove();
			}
		});
		assert.equal(await first, true);
		assert.equal(await second, true, 'both callers receive the shared result');
		assert.equal(
			bridge.snapshot().find(entry => entry.id === readyId).state,
			'owned'
		);
		assert.equal(await bridge.activate(readyId), true, 'owned re-activates true');
		assert.equal(prepareCalls.length, 1, 'owned does not prepare again');

		const button = env.b.root.querySelector('[data-name="ready"]');
		button.dispatchEvent(new env.b.window.Event('click', { bubbles: true }));
		button.dispatchEvent(new env.b.window.Event('click', { bubbles: true }));
		env.b.root
			.querySelector('[data-name="ready-input"]')
			.dispatchEvent(new env.b.window.Event('input', { bubbles: true }));
		assert.equal(clicks.count, 2, 'committed click listener fires');
		assert.equal(inputs.count, 1, 'committed input listener fires');

		// The server gives up on flaky, then prepare fails once and retries.
		const loadError = new Error('flaky load ' + kind);
		flaky.reject(loadError);
		waiting.resolve();
		await env.done;
		env.appendNew();
		assert.equal(
			bridge.snapshot().find(entry => entry.id === flakyId).state,
			'client'
		);
		const failed = bridge.activate(flakyId);
		assert.equal(prepareCalls.length, 2);
		assert.equal(prepareCalls[1].mode, 'client');
		deferreds.get(flakyId).reject(loadError);
		assert.equal(await failed, false);
		assert.equal(reported.length, 1);
		assert.equal(reported[0].error, loadError);
		assert.equal(reported[0].id, flakyId);
		assert.equal(
			bridge.snapshot().find(entry => entry.id === flakyId).state,
			'client',
			'the range stays valid for a retry'
		);
		const retry = bridge.activate(flakyId);
		assert.equal(prepareCalls.length, 3, 'retry starts a fresh prepare');
		deferreds.get(flakyId).resolve({ commit() {}, dispose() {} });
		assert.equal(await retry, true, 'retry after a rejected prepare succeeds');

		// Disconnect revokes everything and tears committed listeners down.
		bridge.disconnect();
		bridge.disconnect();
		assert.equal(await bridge.activate(readyId), false);
		const freshButton = env.b.root.querySelector('[data-name="ready"]');
		freshButton.dispatchEvent(new env.b.window.Event('click', { bubbles: true }));
		assert.equal(clicks.count, 2, 'dispose removed the click listener');
		assert.equal(env.b.root.querySelector('[data-name="ready-input"]'), null);
	}
});

scenario('ancestry', async assert => {
	for (const kind of KINDS) {
		const innerA = gate('innerA');
		const innerB = gate('innerB');
		const outer = outerGate('outer', [innerA.vnode, innerB.vnode]);
		const sibling = gate('sibling');
		const env = await harness(
			kind,
			h('section', null, outer.vnode, sibling.vnode)
		);
		const bridge = env.makeBridge();
		const shell = bridge.snapshot();
		const outerEntry = shell.find(entry => entry.parentId === null);
		const children = shell.filter(entry => entry.parentId === outerEntry.id);
		assert.equal(children.length, 2, `${kind}: both children nest in outer`);
		assert.ok(shell.indexOf(outerEntry) < shell.indexOf(children[0]));
		assert.equal(outerEntry.state, 'pending');

		// Resolve and hand off both children independently.
		innerA.resolve();
		innerB.resolve();
		await env.tick();
		env.appendNew();
		env.flush();
		const [idA, idB] = children.map(entry => entry.id);
		const commits = [];
		const disposes = [];
		const signals = [];
		const clicks = { count: 0 };
		// A single bridge owns the DOM markers for this render.
		const prepareBridge = env.makeBridge({
			prepare: details => {
				signals.push(details.signal);
				return Promise.resolve({
					commit() {
						commits.push(details.id);
						const target = env.b.root.querySelector(
							'[data-name="' + (details.id === idA ? 'innerA' : 'innerB') + '"]'
						);
						target.addEventListener('click', () => clicks.count++);
					},
					dispose() {
						disposes.push(details.id);
						const target = env.b.root.querySelector(
							'[data-name="' + (details.id === idA ? 'innerA' : 'innerB') + '"]'
						);
						if (target) target.replaceWith(target.cloneNode(true));
					}
				});
			}
		});
		const a = prepareBridge.activate(idA);
		const b2 = prepareBridge.activate(idB);
		assert.equal(await a, true);
		assert.equal(await b2, true);
		assert.deepEqual([...commits].sort(), [idA, idB].sort());
		env.b.root
			.querySelector('[data-name="innerA"]')
			.dispatchEvent(new env.b.window.Event('click', { bubbles: true }));
		assert.equal(clicks.count, 1, 'child listener is live before revocation');

		// The outer scope is abandoned by the server: its descendants lose their
		// independent server results immediately.
		const failure = new Error('outer gone ' + kind);
		sibling.resolve();
		outer.reject(failure);
		await env.done;
		env.appendNew();
		env.flush();
		const after = prepareBridge.snapshot();
		assert.equal(
			after.find(entry => entry.id === outerEntry.id).state,
			'client'
		);
		assert.ok(
			after
				.filter(entry => entry.id === idA || entry.id === idB)
				.every(entry => entry.state === 'removed'),
			`${kind}: descendants are invalidated with the outer scope`
		);
		assert.deepEqual([...disposes].sort(), [idA, idB].sort());
		assert.ok(signals.every(signal => signal.aborted), 'child signals abort');
		assert.equal(await prepareBridge.activate(idA), false);
		env.b.root
			.querySelector('[data-name="innerA"]')
			.dispatchEvent(new env.b.window.Event('click', { bubbles: true }));
		assert.equal(clicks.count, 1, 'revocation removed the child listener');

		// The client rebuilds the outer scope itself; dead descendants stay dead.
		assert.equal(await prepareBridge.activate(outerEntry.id), true);
		assert.equal(
			prepareBridge
				.snapshot()
				.find(entry => entry.id === outerEntry.id).state,
			'owned'
		);
		assert.equal(
			prepareBridge.snapshot().filter(entry => entry.state !== 'removed').length,
			2,
			`${kind}: outer and the unrelated sibling stay live`
		);

		// The sibling boundary was never touched.
		sibling.resolve();
		await env.tick();
		env.appendNew();
		env.flush();
		const siblingId = shell.find(entry => entry.parentId === null && entry.id !== outerEntry.id).id;
		assert.equal(
			prepareBridge.snapshot().find(entry => entry.id === siblingId).state,
			'server'
		);
		assert.equal(await prepareBridge.activate(siblingId), true, 'sibling still hands off');

		// A successful outer handoff also revokes its descendants before the
		// outer commit runs, and the child dispose is invoked exactly once.
		const nested = nestedGates('okOuter', 'okInner');
		const env2 = await harness(kind, h('section', null, nested.vnode));
		const bridge2 = env2.makeBridge();
		nested.resolveOuter();
		await env2.tick();
		nested.resolveInner();
		await env2.tick();
		env2.appendNew();
		env2.flush();
		const snap2 = bridge2.snapshot();
		const outer2 = snap2.find(entry => entry.parentId === null);
		const inner2 = snap2.find(entry => entry.parentId === outer2.id);
		assert.equal(outer2.state, 'server');
		assert.equal(inner2.state, 'server');
		const order = [];
		const b3 = env2.makeBridge({
			prepare: details =>
				Promise.resolve({
					commit() {
						order.push('commit:' + details.id);
						if (details.id === outer2.id) {
							// The descendant must already be gone at this point.
							assert.equal(
								b3
									.snapshot()
									.filter(entry => entry.id === inner2.id && entry.state !== 'removed')
									.length,
								0,
								'descendant revoked before the outer commit'
							);
						}
					},
					dispose() {
						order.push('dispose:' + details.id);
					}
				})
		});
		assert.equal(await b3.activate(inner2.id), true);
		assert.equal(await b3.activate(outer2.id), true);
		// The inner scope commits first; the outer handoff then disposes it
		// before running the outer commit.
		assert.deepEqual(order, [
			'commit:' + inner2.id,
			'dispose:' + inner2.id,
			'commit:' + outer2.id
		]);
		assert.equal(
			b3.snapshot().find(entry => entry.id === inner2.id).state,
			'removed'
		);
		assert.equal(
			b3.snapshot().find(entry => entry.id === outer2.id).state,
			'owned'
		);
	}
});

scenario('cancel', async assert => {
	for (const kind of KINDS) {
		const aborted = gate('aborted');
		const sibling = gate('sibling');
		const env = await harness(
			kind,
			h('section', null, aborted.vnode, sibling.vnode)
		);
		const [abortId, siblingId] = env
			.makeBridge()
			.snapshot()
			.map(entry => entry.id);

		// Server abort: the pending scope is handed to the client.
		const reason = new Error('aborted ' + kind);
		env.abort(reason);
		await env.done;
		env.appendNew();
		const bridge = env.makeBridge();
		assert.equal(
			bridge.snapshot().find(entry => entry.id === abortId).state,
			'client'
		);
		// Every boundary still pending at abort time reports the same reason.
		assert.ok(env.errors.length >= 1);
		assert.ok(env.errors.every(error => error === reason));
		assert.equal(
			bridge.snapshot().find(entry => entry.id === siblingId).state,
			'client',
			`${kind}: the pending sibling is also handed to the client`
		);

		// Removal while prepare is in flight: the late result is disposed once,
		// never committed, and activate() resolves false.
		const events = { commit: 0, dispose: 0 };
		let releaseRemoval;
		const removalBridge = env.makeBridge({
			prepare: () =>
				new Promise(resolve => {
					releaseRemoval = () =>
						resolve({
							commit() {
								events.commit++;
							},
							dispose() {
								events.dispose++;
							}
						});
				})
		});
		const activation = removalBridge.activate(abortId);
		assert.equal(
			removalBridge.snapshot().find(entry => entry.id === abortId).preparing,
			true
		);
		const start = comments(env.b.root).find(
			node => node.data === '$h!:' + abortId
		);
		const end = comments(env.b.root).find(
			node => node.data === '/$h:' + abortId
		);
		const parent = start.parentNode;
		let node = start;
		while (node && node !== end) {
			const next = node.nextSibling;
			node.remove();
			node = next;
		}
		end.remove();
		releaseRemoval();
		assert.equal(await activation, false, 'removal settles the activate');
		await env.tick();
		assert.equal(events.commit, 0, 'the late result is not committed');
		assert.equal(events.dispose, 1, 'the late result is disposed once');
		parent.append(env.b.document.createComment('$h!:' + abortId));
		assert.equal(
			await removalBridge.activate(abortId),
			false,
			'a same-id marker cannot resurrect the tombstoned scope'
		);

		// Disconnect while prepare is still running, including a prepare that
		// never settles: revocation must end the activate() anyway.
		let releaseLate;
		const disconnectBridge = env.makeBridge({
			prepare: ({ signal }) =>
				new Promise(resolve => {
					if (signal.aborted) return;
					releaseLate = () =>
						resolve({
							commit() {
								events.commit++;
							},
							dispose() {
								events.dispose++;
							}
						});
				})
		});
		const pending = disconnectBridge.activate(siblingId);
		const hangingBridge = env.makeBridge({
			prepare: () => new Promise(() => {})
		});
		const hanging = hangingBridge.activate(siblingId);
		disconnectBridge.disconnect();
		hangingBridge.disconnect();
		assert.equal(await pending, false, 'disconnect ends a waiting activate');
		assert.equal(await hanging, false, 'a never-settling prepare is still ended');
		releaseLate();
		await env.tick();
		assert.equal(events.commit, 0);
		assert.equal(events.dispose, 2, 'both revoked preparations disposed');
		assert.equal(await disconnectBridge.activate(siblingId), false);
	}
});
