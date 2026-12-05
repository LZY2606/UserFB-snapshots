import assert from 'node:assert/strict';
import { setup } from '../task_support/dom.mjs';

// One warm DOM before importing Sortable so module-level feature detection
// sees a document; every case gets its own fresh setup() afterwards.
setup('<div></div>');
const { default: Sortable } = await import('../src/Sortable.js');

const wait = (ms = 10) => new Promise((resolve) => setTimeout(resolve, ms));

/* ------------------------------------------------------------------ */
/* DOM / tracking helpers                                              */
/* ------------------------------------------------------------------ */

function cardOrder(root) {
	return Array.from(root.children)
		.filter((c) => c.hasAttribute && c.hasAttribute('data-card') &&
			!c.classList.contains('sortable-fallback'))
		.map((c) => c.getAttribute('data-card'));
}

function cardCount(root) {
	if (!root || typeof root.querySelectorAll !== 'function') return 0;
	return Array.from(root.querySelectorAll('[data-card]'))
		.filter((c) => !c.classList || !c.classList.contains('sortable-fallback')).length;
}

function rects(env, entries) {
	for (const [sel, x, y, w, h] of entries) {
		const el = typeof sel === 'string' ? env.document.querySelector(sel) : sel;
		env.rect(el, x, y, w, h);
	}
}

function tracker() {
	const log = [];
	const rec = (name) => (e) => log.push({
		name,
		cancelled: e.cancelled === true,
		restored: e.restored,
		item: e.item && (e.item.getAttribute('data-card') || e.item.id || null),
		from: e.from && (e.from.id || (e.from.getAttribute && e.from.getAttribute('data-col')) || e.from.nodeName || null),
		to: e.to && (e.to.id || (typeof e.to.className === 'string' ? e.to.className : '') || e.to.nodeName || null),
		oldIndex: e.oldIndex,
		newIndex: e.newIndex,
		oldDraggableIndex: e.oldDraggableIndex,
		newDraggableIndex: e.newDraggableIndex
	});
	return {
		log,
		options: {
			onCancel: rec('cancel'),
			onEnd: rec('end'),
			onAdd: rec('add'),
			onRemove: rec('remove'),
			onUpdate: rec('update'),
			onSort: rec('sort'),
			onChange: rec('change')
		}
	};
}

const names = (t) => t.log.map((r) => r.name);
const lastOf = (t, name) => [...t.log].reverse().find((r) => r.name === name);
const countOf = (t, name) => t.log.filter((r) => r.name === name).length;

let currentMode = 'native';

function baseOptions(track, extra = {}) {
	return {
		animation: 0,
		draggable: '[data-card]',
		group: { name: 'nested' },
		// The 'fallback' half drives the forceFallback (mousemove/emulate) path.
		forceFallback: currentMode === 'fallback',
		...track.options,
		...extra
	};
}

function teardown(insts) {
	for (const inst of insts) {
		try { inst.cancel(); } catch (_) { /* already settled */ }
		try { inst.destroy(); } catch (_) { /* noop */ }
	}
}

/* ------------------------------------------------------------------ */
/* Real-event drivers for both drag paths                              */
/* ------------------------------------------------------------------ */

async function nativeStart(env, inst, card, x, y, type = 'mousedown', props = {}) {
	env.event(type, { clientX: x, clientY: y, button: 0, ...props }, card);
	if (type === 'pointerdown') {
		// pointerdown path still needs the native dragstart handshake.
	}
	env.event('dragstart', { clientX: x, clientY: y, dataTransfer: { setData() {}, effectAllowed: '' } }, card);
	await wait(20);
	assert.equal(Sortable.active, inst, 'Sortable.active should be the source instance');
}

async function fallbackStart(env, inst, card, x, y) {
	env.event('mousedown', { clientX: x, clientY: y, button: 0 }, card);
	await wait(5);
	env.event('mousemove', { clientX: x + 3, clientY: y + 3 }, env.document);
	await wait(20);
	assert.equal(Sortable.active, inst, 'Sortable.active should be the fallback source');
	// The 50ms interval calls the same emulator; drive it explicitly so the
	// suite is deterministic. Commit/cancel still clear the interval.
	clearInterval(inst._loopId);
}

function nativeOver(env, target, x, y) {
	env.event('dragover', { clientX: x, clientY: y, dataTransfer: {} }, target);
}

function fallbackMove(env, inst, x, y) {
	env.event('mousemove', { clientX: x, clientY: y }, env.document);
	inst._emulateDragOver();
}

async function nativeCommit(env, x, y) {
	env.event('drop', { clientX: x, clientY: y }, env.document);
	await wait(5);
}

async function fallbackCommit(env, x, y) {
	env.event('mouseup', { clientX: x, clientY: y }, env.document);
	await wait(5);
}

async function startDrag(mode, env, inst, card, x, y) {
	if (mode === 'native') return nativeStart(env, inst, card, x, y);
	return fallbackStart(env, inst, card, x, y);
}

function moveOver(mode, env, sourceInst, target, x, y) {
	if (mode === 'native') nativeOver(env, target, x, y);
	else fallbackMove(env, sourceInst, x, y);
}

async function commitDrag(mode, env, x, y) {
	if (mode === 'native') await nativeCommit(env, x, y);
	else await fallbackCommit(env, x, y);
}

async function cancelApi(inst) {
	inst.cancel();
	await wait(5);
}

async function cancelEscape(env) {
	env.event('keydown', { key: 'Escape', keyCode: 27 }, env.document);
	await wait(5);
}

async function cancelSignal(env, type) {
	env.event(type, {}, env.document);
	await wait(5);
}

async function forBoth(check, fn) {
	for (const mode of ['native', 'fallback']) {
		currentMode = mode;
		await fn(mode, check);
	}
	currentMode = 'native';
}

/* ------------------------------------------------------------------ */
/* Fixtures                                                            */
/* ------------------------------------------------------------------ */

const CAP3_HTML = `
<div id="board">
	<div id="colsWrap">
		<div id="colA"><div class="card" data-card="A1" id="A1">A1</div><div class="card" data-card="A2" id="A2">A2</div></div>
		<div id="colB"><div class="card" data-card="B1" id="B1">B1</div></div>
	</div>
	<div id="outerZone">OUTER</div>
</div>
<div id="voidZone">VOID</div>`;

function cap3Env() {
	const env = setup(CAP3_HTML);
	const doc = env.document;
	rects(env, [
		['#board', 0, 0, 760, 520],
		['#colsWrap', 0, 40, 760, 240],
		['#colA', 24, 70, 160, 180],
		['#A1', 24, 70, 160, 36],
		['#A2', 24, 114, 160, 36],
		['#colB', 240, 70, 160, 180],
		['#B1', 240, 70, 160, 36],
		['#outerZone', 24, 340, 712, 90],
		['#voidZone', 0, 560, 760, 120]
	]);
	return env;
}

const TOGGLE_HTML = `
<div id="board">
	<div id="colsWrap">
		<div id="colA"><div class="card" data-card="A1" id="A1">A1</div><div class="card" data-card="A2" id="A2">A2</div><div class="card" data-card="A3" id="A3">A3</div></div>
		<div id="colB"><div class="card" data-card="B1" id="B1">B1</div></div>
	</div>
	<div id="outerZone">OUTER</div>
</div>`;

function toggleEnv() {
	const env = setup(TOGGLE_HTML);
	rects(env, [
		['#board', 0, 0, 760, 520],
		['#colsWrap', 0, 40, 760, 260],
		['#colA', 24, 70, 160, 220],
		['#A1', 24, 70, 160, 34],
		['#A2', 24, 112, 160, 34],
		['#A3', 24, 154, 160, 34],
		['#colB', 240, 70, 160, 180],
		['#B1', 240, 70, 160, 34],
		['#outerZone', 24, 340, 712, 90]
	]);
	return env;
}

const CANCEL_HTML = `<div id="src"><div class="card" data-card="S1" id="S1">S1</div></div>
<div id="dst"><div class="card" data-card="D1" id="D1">D1</div></div>`;

function cancelEnv() {
	const env = setup(CANCEL_HTML);
	rects(env, [
		['#src', 0, 0, 240, 140],
		['#S1', 12, 12, 216, 40],
		['#dst', 320, 0, 240, 220],
		['#D1', 332, 12, 216, 40]
	]);
	return env;
}

const ANCHOR_HTML = `<div id="src"><div class="card" data-card="P" id="P">P</div><div class="card" data-card="X" id="X">X</div><div class="card" data-card="S" id="S">S</div></div>
<div id="dst"><div class="card" data-card="D1" id="D1">D1</div></div>`;

function anchorEnv() {
	const env = setup(ANCHOR_HTML);
	rects(env, [
		['#src', 0, 0, 300, 120],
		['#P', 0, 10, 90, 34],
		['#X', 100, 10, 90, 34],
		['#S', 200, 10, 90, 34],
		['#dst', 400, 0, 200, 120],
		['#D1', 410, 10, 180, 34]
	]);
	return env;
}

const DISCONNECT_HTML = `<div id="boardWrap"><div id="src"><div class="card" data-card="X" id="X">X</div></div></div>
<div id="dst"><div class="card" data-card="D" id="D">D</div></div>`;

function disconnectEnv() {
	const env = setup(DISCONNECT_HTML);
	rects(env, [
		['#boardWrap', 0, 0, 260, 140],
		['#src', 0, 0, 220, 120],
		['#X', 10, 10, 180, 34],
		['#dst', 320, 0, 220, 120],
		['#D', 330, 10, 180, 34]
	]);
	return env;
}

function addCard(env, parent, id) {
	const card = env.document.createElement('div');
	card.className = 'card';
	card.setAttribute('data-card', id);
	card.id = id;
	card.textContent = id;
	parent.appendChild(card);
	return card;
}

/* ------------------------------------------------------------------ */
/* Cases                                                               */
/* ------------------------------------------------------------------ */

const cases = [
	{
		name: 'full-common-ancestor-allows-internal-transfer-both-paths',
		async run(check) {
			await forBoth(check, async (mode) => {
				const env = cap3Env();
				const doc = env.document;
				const boardEl = doc.querySelector('#board');
				const colA = doc.querySelector('#colA');
				const colB = doc.querySelector('#colB');
				const A1 = doc.querySelector('#A1');
				const A2 = doc.querySelector('#A2');
				const B1 = doc.querySelector('#B1');

				const tb = tracker(), ta = tracker(), tbb = tracker();
				let storeCalls = 0;
				const store = { set() { storeCalls++; } };
				const board = new Sortable(boardEl, baseOptions(tb, { nestedDrop: true, dropCapacity: 3, store }));
				const aInst = new Sortable(colA, baseOptions(ta, { nestedDrop: true, dropCapacity: Infinity, store }));
				const bInst = new Sortable(colB, baseOptions(tbb, { nestedDrop: true, dropCapacity: 2, store }));
				const insts = [board, aInst, bInst];

				try {
					check(cardCount(boardEl), 3); // A1 A2 B1 = board capacity exactly
					await startDrag(mode, env, aInst, A1, 100, 88);
					moveOver(mode, env, aInst, B1, 320, 90);

					check(cardOrder(colB), ['B1', 'A1']);
					check(cardOrder(colA), ['A2']);
					check(cardCount(boardEl), 3);
					assert.equal(A1.parentNode, colB, 'preview moves the original node');
					check(countOf(tbb, 'change'), 1);

					await commitDrag(mode, env, 320, 90);

					check(A1.parentNode === colB, true);
					check(cardOrder(colB), ['B1', 'A1']);
					check(cardOrder(colA), ['A2']);
					check(names(ta), ['remove', 'sort', 'end']);
					check(names(tbb), ['change', 'add', 'sort']);
					check(lastOf(ta, 'end').oldIndex, 0);
					check(lastOf(ta, 'end').newDraggableIndex, 1);
					check(lastOf(tbb, 'add').newDraggableIndex, 1);
					check(lastOf(ta, 'end').cancelled, false);
					check(storeCalls >= 2, true); // target save + source save on cross-container commit
					assert.equal(Sortable.active, null);
				} finally {
					teardown(insts);
					await wait(5);
				}
			});
		}
	},

	{
		name: 'inner-capacity-full-rejected-and-outer-board-receives',
		async run(check) {
			await forBoth(check, async (mode) => {
				const env = cap3Env();
				const doc = env.document;
				const boardEl = doc.querySelector('#board');
				const colA = doc.querySelector('#colA');
				const colB = doc.querySelector('#colB');
				const outerZone = doc.querySelector('#outerZone');
				const A1 = doc.querySelector('#A1');
				const A2 = doc.querySelector('#A2');
				const B1 = doc.querySelector('#B1');

				const tb = tracker(), ta = tracker(), tbb = tracker();
				let storeCalls = 0;
				const store = { set() { storeCalls++; } };
				const board = new Sortable(boardEl, baseOptions(tb, { nestedDrop: true, dropCapacity: 3, store }));
				const aInst = new Sortable(colA, baseOptions(ta, { nestedDrop: true, dropCapacity: Infinity, store }));
				const bInst = new Sortable(colB, baseOptions(tbb, { nestedDrop: true, dropCapacity: 2, store }));
				const insts = [board, aInst, bInst];

				try {
					// First transfer fills B (B1 + A1 = capacity 2) while the
					// board stays at its capacity 3 via a net-zero internal move.
					await startDrag(mode, env, aInst, A1, 100, 88);
					moveOver(mode, env, aInst, B1, 320, 90);
					await commitDrag(mode, env, 320, 90);
					check(cardOrder(colB), ['B1', 'A1']);

					for (const t of [tb, ta, tbb]) t.log.length = 0;
					storeCalls = 0;

					// Now A2 tries the full inner B: capacity rejects it; the
					// search must continue outward to the board.
					await startDrag(mode, env, aInst, A2, 100, 132);
					moveOver(mode, env, aInst, B1, 320, 90);

					check(cardOrder(colB), ['B1', 'A1']); // inner did not receive A2
					check(A2.parentNode === boardEl, true); // outer board won the preview
					check(cardOrder(boardEl), ['A2']); // board's directly managed cards
					check(countOf(tbb, 'change'), 0);

					// Move onto the board's own zone and release there.
					moveOver(mode, env, aInst, outerZone, 380, 385);
					await commitDrag(mode, env, 380, 385);

					check(cardOrder(boardEl), ['A2']);
					check(cardOrder(colA), []);
					check(cardOrder(colB), ['B1', 'A1']);
					check(names(ta), ['remove', 'sort', 'end']);
					check(names(tb), ['change', 'add', 'sort']);
					check(lastOf(ta, 'end').newIndex, 2); // raw sibling index among board children
					check(lastOf(ta, 'end').newDraggableIndex, 0);
					check(lastOf(tb, 'add').newDraggableIndex, 0);
					check(lastOf(ta, 'end').to, 'board');
					check(storeCalls, 2);
					assert.equal(A2.parentNode, boardEl);
				} finally {
					teardown(insts);
					await wait(5);
				}
			});
		}
	},

	{
		name: 'external-insert-after-preview-makes-release-cancel',
		async run(check) {
			await forBoth(check, async (mode) => {
				const env = cancelEnv();
				const doc = env.document;
				const src = doc.querySelector('#src');
				const dst = doc.querySelector('#dst');
				const S1 = doc.querySelector('#S1');
				const D1 = doc.querySelector('#D1');

				const ts = tracker(), td = tracker();
				let storeCalls = 0;
				const store = { set() { storeCalls++; } };
				const sInst = new Sortable(src, baseOptions(ts, { nestedDrop: true, dropCapacity: Infinity, store }));
				const dInst = new Sortable(dst, baseOptions(td, { nestedDrop: true, dropCapacity: 2, store }));
				const insts = [sInst, dInst];

				try {
					await startDrag(mode, env, sInst, S1, 120, 32);
					moveOver(mode, env, sInst, D1, 440, 44);
					check(cardOrder(dst), ['D1', 'S1']);
					assert.equal(S1.parentNode, dst);

					// External mutation during the drag: an extra card is
					// inserted into the target beyond its capacity.
					addCard(env, dst, 'X');
					check(cardCount(dst), 3);

					// Release at the same spot: final re-resolution uses live
					// DOM/capacity and finds no legal container -> cancel.
					await commitDrag(mode, env, 440, 44);

					check(S1.parentNode === src, true);
					check(cardOrder(src), ['S1']);
					check(cardOrder(dst), ['D1', 'X']);
					check(names(ts), ['cancel', 'end']);
					check(countOf(ts, 'cancel'), 1);
					check(countOf(ts, 'end'), 1);
					check(lastOf(ts, 'cancel').cancelled, true);
					check(lastOf(ts, 'cancel').restored, true);
					check(lastOf(ts, 'cancel').item, 'S1');
					check(lastOf(ts, 'cancel').from, 'src');
					check(lastOf(ts, 'cancel').to, 'src');
					check(ts.log.filter((r) => ['add', 'remove', 'update', 'sort'].includes(r.name)).length, 0);
					check(td.log.filter((r) => ['add', 'remove', 'update', 'sort'].includes(r.name)).length, 0);
					check(storeCalls, 0);
					check(names(ts)[0], 'cancel'); // cancel precedes end
				} finally {
					teardown(insts);
					await wait(5);
				}
			});
		}
	},

	{
		name: 'dropcapacity-option-change-and-recount-after-cancel',
		async run(check) {
			await forBoth(check, async (mode) => {
				const env = cancelEnv();
				const doc = env.document;
				const src = doc.querySelector('#src');
				const dst = doc.querySelector('#dst');
				const S1 = doc.querySelector('#S1');
				const D1 = doc.querySelector('#D1');

				const ts = tracker(), td = tracker();
				const sInst = new Sortable(src, baseOptions(ts, { nestedDrop: true, dropCapacity: Infinity }));
				const dInst = new Sortable(dst, baseOptions(td, { nestedDrop: true, dropCapacity: 1 }));
				const insts = [sInst, dInst];

				try {
					await startDrag(mode, env, sInst, S1, 120, 32);
					moveOver(mode, env, sInst, D1, 440, 44);
					// dst cap 1 already holds D1: the candidate would make 2.
					check(S1.parentNode === src, true);
					check(cardOrder(dst), ['D1']);

					// Live option change during the drag must be picked up.
					dInst.option('dropCapacity', 5);
					check(dInst.options.dropCapacity, 5);
					moveOver(mode, env, sInst, D1, 440, 44);
					check(cardOrder(dst), ['D1', 'S1']);

					await cancelApi(sInst);
					check(lastOf(ts, 'cancel').restored, true);
					check(cardOrder(src), ['S1']);
					check(cardOrder(dst), ['D1']);

					// After cancel, quota is recomputed from the current DOM:
					// five externally added cards put dst at 6 > new cap 5.
					for (let i = 1; i <= 5; i++) addCard(env, dst, 'E' + i);
					check(cardCount(dst), 6);

					await startDrag(mode, env, sInst, S1, 120, 32);
					moveOver(mode, env, sInst, D1, 440, 44);
					check(S1.parentNode === src, true); // capacity recomputed, rejection live
					check(cardOrder(dst).length, 6);

					dInst.option('dropCapacity', 10);
					moveOver(mode, env, sInst, D1, 440, 44);
					check(cardOrder(dst), ['D1', 'E1', 'E2', 'E3', 'E4', 'E5', 'S1']);

					await cancelEscape(env);
					check(countOf(ts, 'cancel'), 2);
					check(lastOf(ts, 'end').cancelled, true);
					check(S1.parentNode === src, true);
				} finally {
					teardown(insts);
					await wait(5);
				}
			});
		}
	},

	{
		name: 'toggle-inner-rule-accepts-or-rejects-then-outer-receives',
		async run(check) {
			await forBoth(check, async (mode) => {
				const env = toggleEnv();
				const doc = env.document;
				const boardEl = doc.querySelector('#board');
				const colA = doc.querySelector('#colA');
				const colB = doc.querySelector('#colB');
				const outerZone = doc.querySelector('#outerZone');
				const A1 = doc.querySelector('#A1');
				const A2 = doc.querySelector('#A2');
				const A3 = doc.querySelector('#A3');
				const B1 = doc.querySelector('#B1');

				const tb = tracker(), ta = tracker(), tbb = tracker();
				let rejectInnerMove = false;
				let groupPutAllowed = true;

				const aInst = new Sortable(colA, baseOptions(ta, {
					nestedDrop: true,
					dropCapacity: Infinity,
					onMove(evt) {
						if (rejectInnerMove && evt.to === colB) return false;
						return undefined;
					}
				}));
				const bInst = new Sortable(colB, baseOptions(tbb, {
					nestedDrop: true,
					dropCapacity: Infinity,
					group: { name: 'nested', put: () => groupPutAllowed }
				}));
				const board = new Sortable(boardEl, baseOptions(tb, { nestedDrop: true, dropCapacity: Infinity }));
				const insts = [board, aInst, bInst];

				try {
					// Phase 1: inner rule accepts -> A1 enters colB.
					await startDrag(mode, env, aInst, A1, 100, 87);
					moveOver(mode, env, aInst, B1, 320, 87);
					check(cardOrder(colB), ['B1', 'A1']);
					await commitDrag(mode, env, 320, 87);
					check(names(tbb).includes('add'), true);
					for (const t of [tb, ta, tbb]) t.log.length = 0;

					// Phase 2: switch the inner onMove rule to reject. The same
					// pointer over colB must fall through to the board and the
					// release at that spot must commit to the outer container.
					rejectInnerMove = true;
					await startDrag(mode, env, aInst, A2, 100, 129);
					moveOver(mode, env, aInst, B1, 320, 87);
					check(cardOrder(colB), ['B1', 'A1']);
					check(A2.parentNode === boardEl, true);
					check(cardOrder(boardEl), ['A2']);
					await commitDrag(mode, env, 320, 87);
					check(A2.parentNode === boardEl, true);
					check(lastOf(ta, 'end').to, 'board');
					check(names(ta), ['remove', 'sort', 'end']);
					check(names(tb), ['change', 'add', 'sort']);
					for (const t of [tb, ta, tbb]) t.log.length = 0;

					// Phase 3: switch the inner GROUP put rule off at runtime
					// (the mechanism used by the example page checkbox).
					groupPutAllowed = false;
					bInst.option('group', { name: 'nested', put: () => groupPutAllowed });
					check(bInst.options.group.checkPut(bInst, aInst, A3, {}), false);

					await startDrag(mode, env, aInst, A3, 100, 171);
					moveOver(mode, env, aInst, B1, 320, 87);
					check(cardOrder(colB), ['B1', 'A1']);
					check(A3.parentNode === boardEl, true); // outer receives again
					moveOver(mode, env, aInst, outerZone, 380, 385);
					await commitDrag(mode, env, 380, 385);
					check(cardOrder(boardEl), ['A2', 'A3']);
					check(lastOf(ta, 'end').to, 'board');
					assert.equal(A3.parentNode, boardEl);
				} finally {
					teardown(insts);
					await wait(5);
				}
			});
		}
	},

	{
		name: 'single-drag-crosses-two-containers-in-sequence',
		async run(check) {
			await forBoth(check, async (mode) => {
				const env = cap3Env();
				const doc = env.document;
				const boardEl = doc.querySelector('#board');
				const colA = doc.querySelector('#colA');
				const colB = doc.querySelector('#colB');
				const outerZone = doc.querySelector('#outerZone');
				const A1 = doc.querySelector('#A1');
				const B1 = doc.querySelector('#B1');

				const tb = tracker(), ta = tracker(), tbb = tracker();
				const board = new Sortable(boardEl, baseOptions(tb, { nestedDrop: true, dropCapacity: Infinity }));
				const aInst = new Sortable(colA, baseOptions(ta, { nestedDrop: true, dropCapacity: Infinity }));
				const bInst = new Sortable(colB, baseOptions(tbb, { nestedDrop: true, dropCapacity: Infinity }));
				const insts = [board, aInst, bInst];

				try {
					await startDrag(mode, env, aInst, A1, 100, 88);

					// First crossing: outer source colA -> inner colB.
					moveOver(mode, env, aInst, B1, 320, 90);
					check(A1.parentNode === colB, true);
					check(cardOrder(colB), ['B1', 'A1']);

					// Second crossing in the same drag: inner colB -> board.
					moveOver(mode, env, aInst, outerZone, 380, 385);
					check(A1.parentNode === boardEl, true);
					check(cardOrder(boardEl), ['A1']);
					check(cardOrder(colB), ['B1']);
					check(countOf(tb, 'change'), 1);
					check(countOf(tbb, 'change'), 1);

					await commitDrag(mode, env, 380, 385);
					check(A1.parentNode === boardEl, true);
					check(cardOrder(boardEl), ['A1']);
					check(names(ta), ['remove', 'sort', 'end']);
					check(names(tb), ['change', 'add', 'sort']);
					check(lastOf(ta, 'end').oldIndex, 0);
					check(lastOf(ta, 'end').newDraggableIndex, 0);
					check(lastOf(tb, 'add').newDraggableIndex, 0);
					check(lastOf(ta, 'end').cancelled, false);
				} finally {
					teardown(insts);
					await wait(5);
				}
			});
		}
	},

	{
		name: 'illegal-final-landing-reverts-to-source',
		async run(check) {
			await forBoth(check, async (mode) => {
				const env = cap3Env();
				const doc = env.document;
				const colA = doc.querySelector('#colA');
				const colB = doc.querySelector('#colB');
				const voidZone = doc.querySelector('#voidZone');
				const A1 = doc.querySelector('#A1');
				const A2 = doc.querySelector('#A2');
				const B1 = doc.querySelector('#B1');

				const ta = tracker(), tbb = tracker();
				const aInst = new Sortable(colA, baseOptions(ta, { nestedDrop: true, dropCapacity: Infinity }));
				const bInst = new Sortable(colB, baseOptions(tbb, { nestedDrop: true, dropCapacity: Infinity }));
				const insts = [aInst, bInst];

				try {
					await startDrag(mode, env, aInst, A1, 100, 88);
					moveOver(mode, env, aInst, B1, 320, 90);
					check(cardOrder(colB), ['B1', 'A1']);

					// Pointer leaves every Sortable container (void zone).
					moveOver(mode, env, aInst, voidZone, 380, 620);
					check(A1.parentNode === colB, true); // last preview retained during hover

					// Release over the void: final resolution has no container.
					await commitDrag(mode, env, 380, 620);

					check(A1.parentNode === colA, true);
					check(cardOrder(colA), ['A1', 'A2']);
					check(cardOrder(colB), ['B1']);
					check(names(ta), ['cancel', 'end']);
					check(lastOf(ta, 'cancel').cancelled, true);
					check(lastOf(ta, 'cancel').restored, true);
					check(lastOf(ta, 'cancel').to, 'colA');
					check(ta.log.filter((r) => ['add', 'remove', 'update', 'sort'].includes(r.name)).length, 0);
					check(countOf(ta, 'end'), 1);
					assert.equal(A1, doc.querySelector('#A1'));
				} finally {
					teardown(insts);
					await wait(5);
				}
			});
		}
	},

	{
		name: 'deleted-successor-falls-back-to-surviving-predecessor',
		async run(check) {
			await forBoth(check, async (mode) => {
				const env = anchorEnv();
				const doc = env.document;
				const src = doc.querySelector('#src');
				const dst = doc.querySelector('#dst');
				const P = doc.querySelector('#P');
				const X = doc.querySelector('#X');
				const S = doc.querySelector('#S');
				const D1 = doc.querySelector('#D1');

				const ts = tracker(), td = tracker();
				const sInst = new Sortable(src, baseOptions(ts, { nestedDrop: true, dropCapacity: Infinity }));
				const dInst = new Sortable(dst, baseOptions(td, { nestedDrop: true, dropCapacity: Infinity }));
				const insts = [sInst, dInst];

				try {
					await startDrag(mode, env, sInst, X, 145, 27);
					moveOver(mode, env, sInst, D1, 500, 40);
					check(cardOrder(dst), ['D1', 'X']);
					assert.equal(X.parentNode, dst);

					// Original successor S is deleted; a new card N is inserted
					// after the surviving predecessor P while dragging.
					S.parentNode.removeChild(S);
					const N = addCard(env, src, 'N');
					check(cardOrder(src), ['P', 'N']);
					check(S.isConnected, false);

					await cancelApi(sInst);

					check(cardOrder(src), ['P', 'X', 'N']);
					check(X.parentNode === src, true);
					assert.equal(X, doc.querySelector('#X'));
					assert.equal(N.parentNode, src, 'external insertion preserved');
					check(lastOf(ts, 'cancel').restored, true);
					check(lastOf(ts, 'cancel').to, 'src');
					check(names(ts), ['cancel', 'end']);
					check(td.log.filter((r) => ['add', 'remove', 'update', 'sort'].includes(r.name)).length, 0);
				} finally {
					teardown(insts);
					await wait(5);
				}
			});
		}
	},

	{
		name: 'disconnected-source-container-cancel-reports-restored-false',
		async run(check) {
			await forBoth(check, async (mode) => {
				const env = disconnectEnv();
				const doc = env.document;
				const boardWrap = doc.querySelector('#boardWrap');
				const src = doc.querySelector('#src');
				const dst = doc.querySelector('#dst');
				const X = doc.querySelector('#X');
				const D = doc.querySelector('#D');

				const ts = tracker(), td = tracker();
				const sInst = new Sortable(src, baseOptions(ts, { nestedDrop: true, dropCapacity: Infinity }));
				const dInst = new Sortable(dst, baseOptions(td, { nestedDrop: true, dropCapacity: Infinity }));
				const insts = [sInst, dInst];

				try {
					await startDrag(mode, env, sInst, X, 100, 27);
					moveOver(mode, env, sInst, D, 420, 40);
					check(cardOrder(dst), ['D', 'X']);
					assert.equal(X.parentNode, dst);

					// The source container is detached mid-drag.
					boardWrap.removeChild(src);
					check(src.isConnected, false);

					await cancelApi(sInst);

					check(lastOf(ts, 'cancel').restored, false);
					check(lastOf(ts, 'cancel').from, 'src');
					check(lastOf(ts, 'cancel').to, 'dst');
					check(X.parentNode === dst, true); // kept in last connected container
					check(X.isConnected, true);
					check(names(ts), ['cancel', 'end']);
					check(countOf(ts, 'cancel'), 1);
					check(ts.log.filter((r) => ['add', 'remove', 'update', 'sort'].includes(r.name)).length, 0);
					assert.equal(X, doc.querySelector('#X'));
				} finally {
					teardown(insts);
					await wait(5);
				}
			});
		}
	},

	{
		name: 'reentrant-cancel-from-callback-has-no-side-effects',
		async run(check) {
			await forBoth(check, async (mode) => {
				const env = cancelEnv();
				const doc = env.document;
				const src = doc.querySelector('#src');
				const dst = doc.querySelector('#dst');
				const S1 = doc.querySelector('#S1');
				const D1 = doc.querySelector('#D1');

				const ts = tracker(), td = tracker();
				let cancelCalls = 0;
				let endCalls = 0;
				let reentrantCalls = 0;
				ts.options.onCancel = (e) => {
					ts.log.push({ name: 'cancel', cancelled: e.cancelled === true, restored: e.restored });
					cancelCalls++;
					reentrantCalls += 2;
					sInst.cancel();
					sInst.cancel();
				};
				ts.options.onEnd = (e) => {
					endCalls++;
					ts.log.push({ name: 'end', cancelled: e.cancelled === true });
				};
				const sInst = new Sortable(src, baseOptions(ts, { nestedDrop: true, dropCapacity: Infinity }));
				const dInst = new Sortable(dst, baseOptions(td, { nestedDrop: true, dropCapacity: Infinity }));
				const insts = [sInst, dInst];

				try {
					await startDrag(mode, env, sInst, S1, 120, 32);
					moveOver(mode, env, sInst, D1, 440, 44);
					check(cardOrder(dst), ['D1', 'S1']);

					assert.doesNotThrow(() => sInst.cancel());
					await wait(5);

					check(cancelCalls, 1);
					check(endCalls, 1);
					check(reentrantCalls, 2);
					check(names(ts), ['cancel', 'end']);
					check(ts.log[0].cancelled, true);
					check(S1.parentNode === src, true);

					// Late API calls after settlement are no-ops.
					assert.doesNotThrow(() => { sInst.cancel(); sInst.cancel(); });
					check(cancelCalls, 1);
					check(endCalls, 1);
					assert.equal(Sortable.active, null);
				} finally {
					teardown(insts);
					await wait(5);
				}
			});
		}
	},

	{
		name: 'late-input-ignored-after-cancel-and-second-drag-commits',
		async run(check) {
			await forBoth(check, async (mode) => {
				const env = cancelEnv();
				const doc = env.document;
				const src = doc.querySelector('#src');
				const dst = doc.querySelector('#dst');
				const S1 = doc.querySelector('#S1');
				const D1 = doc.querySelector('#D1');

				const ts = tracker(), td = tracker();
				const sInst = new Sortable(src, baseOptions(ts, { nestedDrop: true, dropCapacity: Infinity }));
				const dInst = new Sortable(dst, baseOptions(td, { nestedDrop: true, dropCapacity: Infinity }));
				const insts = [sInst, dInst];

				try {
					// First drag is cancelled (Escape covers the keyboard trigger).
					await startDrag(mode, env, sInst, S1, 120, 32);
					moveOver(mode, env, sInst, D1, 440, 44);
					check(cardOrder(dst), ['D1', 'S1']);
					await cancelEscape(env);
					check(names(ts), ['cancel', 'end']);
					check(S1.parentNode === src, true);

					// Late input after the drag ended must not move the node.
					env.event('dragover', { clientX: 440, clientY: 44, dataTransfer: {} }, D1);
					env.event('mousemove', { clientX: 440, clientY: 44 }, env.document);
					await wait(5);
					check(S1.parentNode === src, true);
					check(cardOrder(dst), ['D1']);

					// Second drag of the same node commits normally.
					ts.log.length = 0;
					td.log.length = 0;
					await startDrag(mode, env, sInst, S1, 120, 32);
					moveOver(mode, env, sInst, D1, 440, 44);
					await commitDrag(mode, env, 440, 44);

					check(S1.parentNode === dst, true);
					check(cardOrder(dst), ['D1', 'S1']);
					check(names(ts), ['remove', 'sort', 'end']);
					check(lastOf(ts, 'end').cancelled, false);
					check(countOf(ts, 'cancel'), 0);
					check(lastOf(ts, 'end').oldIndex, 0);
					check(lastOf(ts, 'end').newDraggableIndex, 1);
					assert.equal(S1, doc.querySelector('#S1'));
					assert.equal(Sortable.active, null);
				} finally {
					teardown(insts);
					await wait(5);
				}
			});
		}
	},

	{
		name: 'escape-pointercancel-and-touchcancel-all-cancel',
		async run(check) {
			// Escape via the standard mouse/native wiring.
			{
				const env = cancelEnv();
				const doc = env.document;
				const src = doc.querySelector('#src'), dst = doc.querySelector('#dst');
				const S1 = doc.querySelector('#S1'), D1 = doc.querySelector('#D1');
				const ts = tracker(), td = tracker();
				const sInst = new Sortable(src, baseOptions(ts, { nestedDrop: true }));
				const dInst = new Sortable(dst, baseOptions(td, { nestedDrop: true }));
				try {
					await nativeStart(env, sInst, S1, 120, 32);
					nativeOver(env, D1, 440, 44);
					await cancelEscape(env);
					check(S1.parentNode === src, true);
					check(names(ts), ['cancel', 'end']);
					check(lastOf(ts, 'cancel').cancelled, true);
					check(lastOf(ts, 'cancel').restored, true);
				} finally { teardown([sInst, dInst]); await wait(5); }
			}

			// touchcancel on the non-pointer wiring (native draggable path).
			{
				const env = cancelEnv();
				const doc = env.document;
				const src = doc.querySelector('#src'), dst = doc.querySelector('#dst');
				const S1 = doc.querySelector('#S1'), D1 = doc.querySelector('#D1');
				const ts = tracker(), td = tracker();
				const sInst = new Sortable(src, baseOptions(ts, { nestedDrop: true }));
				const dInst = new Sortable(dst, baseOptions(td, { nestedDrop: true }));
				try {
					await nativeStart(env, sInst, S1, 120, 32);
					nativeOver(env, D1, 440, 44);
					await cancelSignal(env, 'touchcancel');
					check(S1.parentNode === src, true);
					check(countOf(ts, 'cancel'), 1);
					check(countOf(ts, 'end'), 1);
					check(lastOf(ts, 'end').cancelled, true);
				} finally { teardown([sInst, dInst]); await wait(5); }
			}

			// pointercancel with supportPointer wiring and pointerdown start.
			{
				const env = cancelEnv();
				const doc = env.document;
				const src = doc.querySelector('#src'), dst = doc.querySelector('#dst');
				const S1 = doc.querySelector('#S1'), D1 = doc.querySelector('#D1');
				const ts = tracker(), td = tracker();
				const sInst = new Sortable(src, baseOptions(ts, { nestedDrop: true, supportPointer: true }));
				const dInst = new Sortable(dst, baseOptions(td, { nestedDrop: true, supportPointer: true }));
				try {
					await nativeStart(env, sInst, S1, 120, 32, 'pointerdown', { pointerType: 'mouse' });
					nativeOver(env, D1, 440, 44);
					check(cardOrder(dst), ['D1', 'S1']);
					await cancelSignal(env, 'pointercancel');
					check(S1.parentNode === src, true);
					check(lastOf(ts, 'cancel').restored, true);
					check(names(ts), ['cancel', 'end']);
				} finally { teardown([sInst, dInst]); await wait(5); }
			}
		}
	}
];

export default cases;
