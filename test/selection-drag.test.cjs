'use strict';
/*
 * Tests for src/easeljs/ui/SelectionDrag.js
 *
 * Every interaction goes through the real EaselJS Stage / Container /
 * MouseEvent dispatch path: stage._dispatchMouseEvent builds real
 * createjs.MouseEvent instances and the events bubble from the hit target up to
 * the Stage where SelectionDrag listens. Escape is dispatched on a fake
 * stage.canvas.ownerDocument keydown target (the no-canvas Node loader ships
 * no DOM).
 */
const test = require('node:test');
const assert = require('node:assert');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const {loadSource} = require('../task_support/load-source.cjs');

const c = loadSource({extra: ['src/easeljs/ui/SelectionDrag.js']});
const {Stage, Container, DisplayObject, MouseEvent, Matrix2D, SelectionDrag} = c;

const NEAR_EPS = 1e-8;
function near(actual, expected, eps) {
	assert.ok(Math.abs(actual - expected) <= (eps == null ? NEAR_EPS : eps),
		`expected ${actual} to be within ${eps == null ? NEAR_EPS : eps} of ${expected}`);
}

// SelectionDrag runs inside the task_support VM context, so its RangeError /
// TypeError constructors are that context's intrinsics, not the outer Node
// realm's. Match on the error name instead of constructor identity.
function assertNamedError(fn, name, message) {
	assert.throws(fn, (err) => !!err && err.name === name, message);
}

// A minimal EventTarget-like ownerDocument that records listeners and can emit.
function createDoc() {
	const listeners = Object.create(null);
	return {
		listeners,
		addEventListener(type, fn) {
			(listeners[type] = listeners[type] || []).push(fn);
		},
		removeEventListener(type, fn) {
			const arr = listeners[type];
			if (!arr) { return; }
			listeners[type] = arr.filter((f) => f !== fn);
		},
		emitKey(event) {
			const arr = listeners.keydown ? listeners.keydown.slice() : [];
			for (const fn of arr) { fn(event); }
		}
	};
}

function setup(options) {
	const doc = createDoc();
	const stage = new Stage(null);
	// The no-canvas loader constructs Stage with null; attach a canvas stub that
	// carries the ownerDocument Escape listens on.
	stage.canvas = {ownerDocument: doc, width: 1200, height: 900};
	const drag = new SelectionDrag(stage, options || {});
	return {c, doc, stage, drag};
}

// DisplayObject with manual local bounds (0,0,w,h) placed at (x,y).
function rect(x, y, w, h) {
	const o = new DisplayObject();
	o.setBounds(0, 0, w, h);
	o.setTransform(x, y);
	return o;
}

// Container with manual content bounds (0,0,w,h) placed at (x,y).
function group(x, y, w, h) {
	const g = new Container();
	g.setBounds(0, 0, w, h);
	g.setTransform(x, y);
	return g;
}

// Dispatch a real bubbling EaselJS mouse event through Stage's own dispatcher,
// exactly like task_support/baseline.cjs does.
function send(stage, target, type, x, y, pointerID) {
	stage._dispatchMouseEvent(target, type, true,
		pointerID == null ? -1 : pointerID,
		{x, y, rawX: x, rawY: y}, null);
}

function gestureDownMoveUp(stage, target, points, pointerID) {
	send(stage, target, 'mousedown', points[0][0], points[0][1], pointerID);
	for (let i = 1; i < points.length; i++) {
		send(stage, target, 'pressmove', points[i][0], points[i][1], pointerID);
	}
	const last = points[points.length - 1];
	send(stage, target, 'pressup', last[0], last[1], pointerID);
}

function lockView(snapshot, axis) {
	const lock = snapshot.locks[axis];
	return lock ? {guide: lock.guide, guideFeature: lock.guideFeature, selectionFeature: lock.selectionFeature} : null;
}


test('SelectionDrag is exposed and validates the capture/release thresholds', () => {
	assert.equal(typeof SelectionDrag, 'function');
	const {stage, drag} = setup();
	assert.equal(drag.capture, 4);
	assert.equal(drag.release, 9);

	const custom = new SelectionDrag(stage, {capture: 2, release: 8});
	assert.equal(custom.capture, 2);
	assert.equal(custom.release, 8);

	const badOptions = [
		{capture: -1, release: 9},
		{capture: 4, release: 4},
		{capture: 9, release: 4},
		{capture: 10, release: 9},
		{capture: Number.NaN, release: 9},
		{capture: 4, release: Number.NaN}
	];
	for (const options of badOptions) {
		assertNamedError(() => new SelectionDrag(stage, options), 'RangeError',
			`expected RangeError for ${JSON.stringify(options)}`);
	}
	assertNamedError(() => new SelectionDrag(null), 'TypeError');

	// Calling the constructor without new still yields a controller.
	const notNew = SelectionDrag(stage, {capture: 1, release: 3});
	assert.ok(notNew instanceof SelectionDrag);
	assert.equal(notNew.capture, 1);
	notNew.dispose();
	custom.dispose();
	drag.dispose();
});


test('idle snapshot shape and a plain drag moves the whole selection with one history entry', () => {
	const {stage, drag} = setup();
	const g = group(100, 100, 40, 30);
	const deco = rect(0, 0, 10, 10);
	stage.addChild(g, deco);
	drag.setSelection([g]);

	assert.deepEqual(drag.snapshot(), {
		active: false,
		delta: {x: 0, y: 0},
		locks: {x: null, y: null},
		undoDepth: 0,
		redoDepth: 0
	});

	send(stage, g, 'mousedown', 500, 500);
	const down = drag.snapshot();
	assert.equal(down.active, true);
	assert.deepEqual(down.delta, {x: 0, y: 0});
	assert.deepEqual(down.locks, {x: null, y: null});
	assert.equal(drag.snapshot().undoDepth, 0);

	send(stage, g, 'pressmove', 510, 505);
	let snap = drag.snapshot();
	assert.equal(snap.active, true);
	assert.deepEqual(snap.delta, {x: 10, y: 5});
	assert.equal(snap.locks.x, null);
	assert.equal(snap.locks.y, null);
	assert.equal(g.x, 110);
	assert.equal(g.y, 105);

	// Every move is computed from the press snapshot, not incrementally.
	send(stage, g, 'pressmove', 530, 510);
	snap = drag.snapshot();
	assert.deepEqual(snap.delta, {x: 30, y: 10});
	assert.equal(g.x, 130);
	assert.equal(g.y, 110);
	assert.equal(deco.x, 0);
	assert.equal(deco.y, 0);

	send(stage, g, 'pressup', 530, 510);
	const after = drag.snapshot();
	assert.equal(after.active, false);
	assert.deepEqual(after.delta, {x: 0, y: 0});
	assert.equal(after.undoDepth, 1);
	assert.equal(after.redoDepth, 0);
	assert.equal(g.x, 130);
	assert.equal(g.y, 110);

	// One drag (two move events) is exactly one undo step restoring all objects.
	assert.equal(drag.undo(), true);
	assert.equal(g.x, 100);
	assert.equal(g.y, 100);
	assert.equal(drag.snapshot().undoDepth, 0);
	assert.equal(drag.snapshot().redoDepth, 1);
	assert.equal(drag.undo(), false); // empty undo stack
	assert.equal(drag.redo(), true);
	assert.equal(g.x, 130);
	assert.equal(g.y, 110);
	assert.equal(drag.snapshot().undoDepth, 1);
	assert.equal(drag.snapshot().redoDepth, 0);
	assert.equal(drag.redo(), false); // empty redo stack
	drag.dispose();
});


test('a press without any movement does not enter history', () => {
	const {stage, drag} = setup();
	const g = group(20, 30, 40, 40);
	stage.addChild(g);
	drag.setSelection([g]);

	send(stage, g, 'mousedown', 100, 100);
	send(stage, g, 'pressup', 100, 100);
	assert.equal(drag.snapshot().undoDepth, 0);
	assert.equal(g.x, 20);
	assert.equal(g.y, 30);

	// Down, a zero-delta move and up also produce no commit.
	send(stage, g, 'mousedown', 100, 100);
	send(stage, g, 'pressmove', 100, 100);
	send(stage, g, 'pressup', 100, 100);
	assert.equal(drag.snapshot().undoDepth, 0);
	assert.equal(g.x, 20);
	drag.dispose();
});


test('selection deduplication keeps the ancestor and the deep target starts the drag once', () => {
	const {stage, drag} = setup();
	const outer = group(40, 30, 200, 160);
	const inner = group(20, 15, 80, 60);
	const leaf = rect(5, 5, 40, 30);
	inner.addChild(leaf);
	outer.addChild(inner);
	stage.addChild(outer);

	// Descendant listed before ancestor: ancestor must still win.
	drag.setSelection([inner, outer, inner]);
	assert.equal(drag._selection.length, 1);
	assert.equal(drag._selection[0], outer);

	const before = leaf.localToGlobal(0, 0);
	near(before.x, 65);
	near(before.y, 50);

	// Press on the deepest leaf inside the selected ancestor subtree.
	send(stage, leaf, 'mousedown', 700, 700);
	assert.equal(drag.snapshot().active, true);
	send(stage, leaf, 'pressmove', 712, 693); // canvas displacement (12, -7)
	send(stage, leaf, 'pressup', 712, 693);

	// Only the ancestor root received a translation; parent/child transforms and
	// parent-child relationships are untouched.
	assert.equal(outer.x, 52);
	assert.equal(outer.y, 23);
	assert.equal(inner.x, 20);
	assert.equal(inner.y, 15);
	assert.equal(leaf.x, 5);
	assert.equal(leaf.y, 5);
	assert.equal(inner.parent, outer);
	assert.equal(leaf.parent, inner);
	const after = leaf.localToGlobal(0, 0);
	near(after.x, 77);
	near(after.y, 43);

	assert.equal(drag.snapshot().undoDepth, 1);
	assert.equal(drag.undo(), true);
	assert.equal(outer.x, 40);
	assert.equal(outer.y, 30);
	near(leaf.localToGlobal(0, 0).x, 65);
	near(leaf.localToGlobal(0, 0).y, 50);
	drag.dispose();
});


test('canvas delta is converted into a scaled parent space', () => {
	const {stage, drag} = setup();
	const parent = new Container();
	parent.setTransform(50, 60, 2, 2, 0);
	const root = rect(0, 0, 10, 10);
	parent.addChild(root);
	stage.addChild(parent);
	drag.setSelection([root]);

	send(stage, root, 'mousedown', 100, 100);
	send(stage, root, 'pressmove', 110, 100); // canvas (10, 0)
	assert.equal(root.x, 5); // parent scale 2 -> half the canvas delta
	assert.equal(root.y, 0);
	near(root.localToGlobal(0, 0).x, 60);
	near(root.localToGlobal(0, 0).y, 60);
	send(stage, root, 'pressup', 110, 100);
	assert.equal(drag.undo(), true);
	assert.equal(root.x, 0);
	drag.dispose();
});


test('canvas delta is converted into a rotated parent space', () => {
	const {stage, drag} = setup();
	const parent = new Container();
	parent.setTransform(100, 100, 1, 1, 90);
	const root = rect(0, 0, 10, 10);
	parent.addChild(root);
	stage.addChild(parent);
	drag.setSelection([root]);

	send(stage, root, 'mousedown', 0, 0);
	send(stage, root, 'pressmove', 10, 0); // canvas (10, 0) under a 90deg parent
	near(root.x, 0, 1e-9);
	near(root.y, -10, 1e-9);
	const origin = root.localToGlobal(0, 0);
	near(origin.x, 110, 1e-8);
	near(origin.y, 100, 1e-8);
	send(stage, root, 'pressup', 10, 0);
	drag.dispose();
});


test('property-transformed roots only change x/y and keep rotation/skew/reg', () => {
	const {stage, drag} = setup();
	const r = rect(0, 0, 30, 20);
	r.setTransform(80, 90, 1, 1, 25, 12, -8, 4, 6);
	stage.addChild(r);
	drag.setSelection([r]);

	send(stage, r, 'mousedown', 0, 0);
	send(stage, r, 'pressmove', 6, 0);
	assert.equal(r.x, 86);
	assert.equal(r.y, 90);
	assert.equal(r.rotation, 25);
	assert.equal(r.skewX, 12);
	assert.equal(r.skewY, -8);
	assert.equal(r.regX, 4);
	assert.equal(r.regY, 6);
	assert.equal(r.transformMatrix, null);
	send(stage, r, 'pressup', 6, 0);
	assert.equal(drag.undo(), true);
	assert.equal(r.x, 80);
	assert.equal(r.y, 90);
	assert.equal(r.rotation, 25);
	drag.dispose();
});


test('transformMatrix roots only mutate tx/ty on the original matrix instance', () => {
	const {stage, drag} = setup();
	const m = new Matrix2D(1, 0.25, 0.5, -2, 4, 6);
	const o = new DisplayObject();
	o.setBounds(0, 0, 8, 7);
	o.transformMatrix = m;
	stage.addChild(o);
	drag.setSelection([o]);

	send(stage, o, 'mousedown', 0, 0);
	send(stage, o, 'pressmove', 10, 4);
	assert.equal(o.transformMatrix, m); // same representation, never replaced
	assert.equal(m.a, 1);
	assert.equal(m.b, 0.25);
	assert.equal(m.c, 0.5);
	assert.equal(m.d, -2);
	near(m.tx, 14);
	near(m.ty, 10);
	assert.equal(o.x, 0);
	assert.equal(o.y, 0);
	send(stage, o, 'pressup', 10, 4);
	assert.equal(drag.snapshot().undoDepth, 1);

	assert.equal(drag.undo(), true);
	near(m.tx, 4);
	near(m.ty, 6);
	assert.equal(o.transformMatrix, m);
	assert.equal(drag.redo(), true);
	near(m.tx, 14);
	near(m.ty, 10);
	drag.dispose();
});


test('canvas bounds handle negative scale with registration and snap to the flipped edge', () => {
	const {stage, drag} = setup({capture: 6, release: 12});
	const r = rect(0, 0, 40, 20);
	// scaleX=-1 with regX=20 mirrors the 0..40 content into canvas x 180..220.
	r.setTransform(200, 150, -1, 1, 0, 0, 0, 20, 10);
	const guide = rect(190, 400, 0, 10); // zero-width x feature at 190
	stage.addChild(r, guide);
	drag.setSelection([r]);
	drag.setGuides([guide]);

	send(stage, r, 'mousedown', 300, 300);
	send(stage, r, 'pressmove', 304, 300); // raw dx=4 -> flipped min edge raw 184, 6px from 190
	const snap = drag.snapshot();
	assert.equal(snap.locks.x.guide, guide);
	assert.equal(snap.locks.x.guideFeature, 'min');
	assert.equal(snap.locks.x.selectionFeature, 'min');
	// Snapped canvas displacement is 10 -> r.x 200+10; the flipped min edge lands at 190.
	assert.equal(r.x, 210);
	near(r.localToGlobal(40, 10).x, 190, 1e-8);
	near(r.localToGlobal(0, 10).x, 230, 1e-8);
	send(stage, r, 'pressup', 304, 300);
	assert.equal(drag.undo(), true);
	assert.equal(r.x, 200);
	drag.dispose();
});


test('guides are filtered by order, visibility chain, alpha, stage membership and selection kinship', () => {
	const {stage, drag} = setup({capture: 4, release: 9});
	const g = group(100, 100, 50, 40);
	stage.addChild(g);

	const valid = rect(260, 400, 0, 20);
	const hiddenGuide = rect(301, 400, 0, 20);
	hiddenGuide.visible = false;
	const alphaZero = rect(303, 400, 0, 20);
	alphaZero.alpha = 0;
	// valid / hiddenGuide / alphaZero are direct stage children; only
	// `detached` below is intentionally left off the stage.
	stage.addChild(valid, hiddenGuide, alphaZero);

	const hiddenWrap = new Container();
	hiddenWrap.visible = false;
	stage.addChild(hiddenWrap);
	const hiddenAncestorChild = rect(302, 400, 0, 20);
	hiddenWrap.addChild(hiddenAncestorChild);

	const detached = rect(304, 400, 0, 20); // never added to stage

	const descInside = rect(0, 0, 10, 10);
	g.addChild(descInside);

	const ancestorWrap = new Container(); // identity transform
	stage.addChild(ancestorWrap);
	ancestorWrap.addChild(g); // g now lives under ancestorWrap

	const sameAsSelection = g;

	const noBounds = new DisplayObject();
	noBounds.setTransform(305, 400);
	stage.addChild(noBounds);

	const zeroScale = rect(306, 400, 10, 10);
	zeroScale.scaleX = 0;
	stage.addChild(zeroScale);

	const nonFinite = rect(307, 400, 10, 10);
	nonFinite.x = Number.NaN;
	stage.addChild(nonFinite);

	drag.setSelection([g]);
	drag.setGuides([
		valid, hiddenGuide, hiddenAncestorChild, alphaZero, detached,
		descInside, ancestorWrap, sameAsSelection,
		noBounds, zeroScale, nonFinite
	]);

	// Deduped order is preserved on the configuration side.
	assert.deepEqual(drag._guides, [
		valid, hiddenGuide, hiddenAncestorChild, alphaZero, detached,
		descInside, ancestorWrap, sameAsSelection,
		noBounds, zeroScale, nonFinite
	]);

	send(stage, g, 'mousedown', 0, 0);
	send(stage, g, 'pressmove', 156, 0); // g min x raw 256 vs valid 260 -> exactly capture
	const snap = drag.snapshot();
	assert.equal(snap.active, true);
	assert.equal(snap.locks.x.guide, valid);
	assert.equal(snap.locks.x.guideFeature, 'min');
	assert.equal(snap.locks.x.selectionFeature, 'min');
	// Only the one eligible, valid guide survived filtering.
	assert.equal(drag._gesture.guides.length, 1);
	assert.equal(drag._gesture.guides[0].obj, valid);
	assert.equal(g.x, 260);
	send(stage, g, 'pressup', 156, 0);
	assert.equal(drag.snapshot().undoDepth, 1);
	drag.dispose();
});


test('with no eligible guide the drag stays free and invalid guides never abort', () => {
	const {stage, drag} = setup();
	const g = group(0, 0, 20, 20);
	stage.addChild(g);
	const bad = new DisplayObject(); // no bounds
	stage.addChild(bad);
	const hidden = rect(50, 0, 0, 10);
	hidden.visible = false;
	stage.addChild(hidden);
	drag.setSelection([g]);
	drag.setGuides([bad, hidden]);

	send(stage, g, 'mousedown', 0, 0);
	send(stage, g, 'pressmove', 12, 7);
	const snap = drag.snapshot();
	assert.equal(snap.locks.x, null);
	assert.equal(snap.locks.y, null);
	assert.deepEqual(snap.delta, {x: 12, y: 7});
	assert.equal(g.x, 12);
	assert.equal(g.y, 7);
	assert.equal(drag._gesture.guides.length, 0);
	send(stage, g, 'pressup', 12, 7);
	drag.dispose();
});


test('capture boundary and release hysteresis hold the feature pair', () => {
	// Inclusive capture at distance 4.
	{
		const {stage, drag} = setup({capture: 4, release: 9});
		const g = group(0, 0, 20, 10);
		const guide = rect(200, 500, 0, 10);
		stage.addChild(g, guide);
		drag.setSelection([g]);
		drag.setGuides([guide]);
		send(stage, g, 'mousedown', 0, 0);
		send(stage, g, 'pressmove', 196, 0); // |200 - (0+196)| = 4
		let snap = drag.snapshot();
		assert.ok(snap.locks.x);
		assert.equal(snap.locks.x.guide, guide);
		assert.equal(snap.locks.x.guideFeature, 'min');
		assert.equal(snap.locks.x.selectionFeature, 'min');
		assert.deepEqual(snap.delta, {x: 200, y: 0});
		assert.equal(g.x, 200);
		send(stage, g, 'pressup', 196, 0);
		drag.dispose();
	}

	// Distance 5 (> capture) is not captured; best tie still outside threshold.
	{
		const {stage, drag} = setup({capture: 4, release: 9});
		const g = group(0, 0, 20, 10);
		const guide = rect(200, 500, 0, 10);
		stage.addChild(g, guide);
		drag.setSelection([g]);
		drag.setGuides([guide]);
		send(stage, g, 'mousedown', 0, 0);
		send(stage, g, 'pressmove', 195, 0);
		const snap = drag.snapshot();
		assert.equal(snap.locks.x, null);
		assert.deepEqual(snap.delta, {x: 195, y: 0});
		assert.equal(g.x, 195);
		send(stage, g, 'pressup', 195, 0);
		drag.dispose();
	}

	// Hysteresis: lock persists through distance exactly release (9) and only
	// releases when the un-snapped distance is strictly greater than release.
	{
		const {stage, drag} = setup({capture: 4, release: 9});
		const g = group(0, 0, 20, 10);
		const a = rect(200, 500, 0, 10);
		const b = rect(212, 520, 0, 10);
		stage.addChild(g, a, b);
		drag.setSelection([g]);
		drag.setGuides([a, b]);
		send(stage, g, 'mousedown', 0, 0);

		send(stage, g, 'pressmove', 196, 0); // capture A at distance 4
		assert.equal(drag.snapshot().locks.x.guide, a);
		assert.equal(g.x, 200);

		send(stage, g, 'pressmove', 208, 0); // raw distance to A = 8, B is 4 away
		let snap = drag.snapshot();
		assert.equal(snap.locks.x.guide, a); // must not jump to closer B
		assert.equal(g.x, 200);

		send(stage, g, 'pressmove', 209, 0); // distance exactly 9 -> still held
		snap = drag.snapshot();
		assert.equal(snap.locks.x.guide, a);
		assert.equal(g.x, 200);

		send(stage, g, 'pressmove', 210, 0); // distance 10 -> release, then capture B
		snap = drag.snapshot();
		assert.equal(snap.locks.x.guide, b);
		assert.equal(snap.locks.x.guideFeature, 'min');
		assert.equal(snap.locks.x.selectionFeature, 'min');
		assert.equal(g.x, 212);

		send(stage, g, 'pressup', 210, 0);
		assert.equal(drag.undo(), true);
		assert.equal(g.x, 0);
		drag.dispose();
	}

	// Release with no other guide in capture range returns to raw following.
	{
		const {stage, drag} = setup({capture: 4, release: 9});
		const g = group(0, 0, 20, 10);
		const a = rect(200, 500, 0, 10);
		stage.addChild(g, a);
		drag.setSelection([g]);
		drag.setGuides([a]);
		send(stage, g, 'mousedown', 0, 0);
		send(stage, g, 'pressmove', 196, 0);
		assert.equal(drag.snapshot().locks.x.guide, a);
		send(stage, g, 'pressmove', 210, 0); // beyond release, nothing else within 4
		const snap = drag.snapshot();
		assert.equal(snap.locks.x, null);
		assert.deepEqual(snap.delta, {x: 210, y: 0});
		assert.equal(g.x, 210);
		send(stage, g, 'pressup', 210, 0);
		drag.dispose();
	}
});


test('a held lock never switches to an adjacent closer line before release', () => {
	const {stage, drag} = setup({capture: 4, release: 9});
	const g = rect(0, 0, 0, 10); // zero-width selection: all x features at 0
	const a = rect(100, 500, 0, 10);
	const b = rect(106, 520, 0, 10);
	stage.addChild(g, a, b);
	drag.setSelection([g]);
	drag.setGuides([a, b]);

	send(stage, g, 'mousedown', 0, 0);
	send(stage, g, 'pressmove', 96, 0); // A distance 4 -> lock A
	assert.equal(drag.snapshot().locks.x.guide, a);
	assert.equal(g.x, 100);

	send(stage, g, 'pressmove', 102, 0); // B is exactly 4 from raw feature, A distance 2
	let snap = drag.snapshot();
	assert.equal(snap.locks.x.guide, a);
	assert.equal(g.x, 100); // glued to A's pair offset

	send(stage, g, 'pressmove', 108, 0); // B distance 2, A distance 8
	snap = drag.snapshot();
	assert.equal(snap.locks.x.guide, a);
	assert.equal(g.x, 100);

	send(stage, g, 'pressmove', 110, 0); // A distance 10 -> release; B distance 4 -> capture B
	snap = drag.snapshot();
	assert.equal(snap.locks.x.guide, b);
	assert.equal(g.x, 106);
	send(stage, g, 'pressup', 110, 0);
	drag.dispose();
});


test('tie breaks by guide order, then guide feature order, then selection feature order', () => {
	// Guide order wins when identical coordinates tie on every feature pair.
	{
		const {stage, drag} = setup({capture: 4, release: 9});
		const g = rect(50, 0, 0, 10);
		const a = rect(50, 400, 0, 10);
		const b = rect(50, 420, 0, 10);
		stage.addChild(g, a, b);
		drag.setSelection([g]);
		drag.setGuides([a, b]);
		send(stage, g, 'mousedown', 0, 0);
		send(stage, g, 'pressmove', 0, 0);
		const lock = lockView(drag.snapshot(), 'x');
		assert.equal(lock.guide, a);
		assert.equal(lock.guideFeature, 'min');
		assert.equal(lock.selectionFeature, 'min');
		send(stage, g, 'pressup', 0, 0);
		drag.dispose();
	}

	// Guide feature order: zero-width selection against a width-4 guide whose
	// min and center features are equidistant from the selection coordinate.
	{
		const {stage, drag} = setup({capture: 4, release: 9});
		const g = rect(1, 0, 0, 10); // selection x feature coordinate 1
		const guide = rect(0, 400, 4, 10); // guide x features 0 / 2 / 4
		stage.addChild(g, guide);
		drag.setSelection([g]);
		drag.setGuides([guide]);
		send(stage, g, 'mousedown', 0, 0);
		send(stage, g, 'pressmove', 0, 0);
		const lock = lockView(drag.snapshot(), 'x');
		assert.equal(lock.guide, guide);
		assert.equal(lock.guideFeature, 'min'); // rank min before center
		assert.equal(lock.selectionFeature, 'min');
		send(stage, g, 'pressup', 0, 0);
		drag.dispose();
	}

	// Selection feature order: zero-width guide at 1 against a width-4 selection
	// whose min and center features are equidistant.
	{
		const {stage, drag} = setup({capture: 4, release: 9});
		const g = group(0, 0, 4, 10); // selection x features 0 / 2 / 4
		const guide = rect(1, 400, 0, 10); // guide x feature 1
		stage.addChild(g, guide);
		drag.setSelection([g]);
		drag.setGuides([guide]);
		send(stage, g, 'mousedown', 0, 0);
		send(stage, g, 'pressmove', 0, 0);
		const lock = lockView(drag.snapshot(), 'x');
		assert.equal(lock.guide, guide);
		assert.equal(lock.guideFeature, 'min');
		assert.equal(lock.selectionFeature, 'min'); // rank min before center
		send(stage, g, 'pressup', 0, 0);
		drag.dispose();
	}
});


test('cancel restores the press snapshot and stale events cannot restart or commit', () => {
	const {stage, drag} = setup();
	const g = group(100, 100, 40, 30);
	stage.addChild(g);
	drag.setSelection([g]);

	send(stage, g, 'mousedown', 500, 500);
	send(stage, g, 'pressmove', 515, 500);
	assert.equal(g.x, 115);
	assert.equal(drag.snapshot().active, true);

	assert.equal(drag.cancel(), true);
	assert.equal(g.x, 100);
	assert.equal(g.y, 100);
	const snap = drag.snapshot();
	assert.equal(snap.active, false);
	assert.deepEqual(snap.delta, {x: 0, y: 0});
	assert.equal(snap.undoDepth, 0);

	// Stale move/up from the cancelled pointer must be ignored.
	send(stage, g, 'pressmove', 520, 500);
	send(stage, g, 'pressup', 520, 500);
	assert.equal(g.x, 100);
	assert.equal(drag.snapshot().active, false);
	assert.equal(drag.snapshot().undoDepth, 0);
	assert.equal(drag.cancel(), false); // no active gesture

	// A fresh gesture after cancel works and commits independently.
	send(stage, g, 'mousedown', 500, 500);
	send(stage, g, 'pressmove', 508, 500);
	send(stage, g, 'pressup', 508, 500);
	assert.equal(g.x, 108);
	assert.equal(drag.snapshot().undoDepth, 1);
	assert.equal(drag.undo(), true);
	assert.equal(g.x, 100);
	drag.dispose();
});


test('Escape on stage.canvas.ownerDocument keydown cancels the gesture', () => {
	const {doc, stage, drag} = setup();
	const g = group(100, 100, 40, 30);
	stage.addChild(g);
	drag.setSelection([g]);

	send(stage, g, 'mousedown', 10, 10);
	send(stage, g, 'pressmove', 40, 20);
	assert.equal(g.x, 130);
	assert.equal(drag.snapshot().active, true);

	doc.emitKey({type: 'keydown', key: 'Escape'});
	assert.equal(g.x, 100);
	assert.equal(g.y, 100);
	assert.equal(drag.snapshot().active, false);
	assert.equal(drag.snapshot().undoDepth, 0);

	// Old press events after Escape are inert.
	send(stage, g, 'pressmove', 999, 999);
	send(stage, g, 'pressup', 999, 999);
	assert.equal(g.x, 100);

	// keyCode 27 is also accepted; Escape while idle is safe.
	send(stage, g, 'mousedown', 10, 10);
	send(stage, g, 'pressmove', 20, 10);
	assert.equal(g.x, 110);
	doc.emitKey({type: 'keydown', keyCode: 27});
	assert.equal(g.x, 100);
	doc.emitKey({type: 'keydown', key: 'Escape'});
	drag.dispose();
});


test('gesture is bound to the pointerID and extra presses/other pointers are ignored', () => {
	const {stage, drag} = setup();
	const g = group(0, 0, 20, 20);
	stage.addChild(g);
	drag.setSelection([g]);

	send(stage, g, 'mousedown', 100, 100, 7);
	assert.equal(drag.snapshot().active, true);

	// A different pointer's moves are ignored.
	send(stage, g, 'pressmove', 110, 100, 8);
	assert.deepEqual(drag.snapshot().delta, {x: 0, y: 0});
	assert.equal(g.x, 0);

	// An additional mousedown from the bound pointer during activity does not
	// restart the gesture (its far-away coordinate must not become the origin).
	send(stage, g, 'mousedown', 999, 999, 7);
	send(stage, g, 'pressmove', 120, 100, 7);
	assert.equal(g.x, 20); // origin stays (100,100)

	// Another pointer's release does not commit.
	send(stage, g, 'pressup', 120, 100, 8);
	assert.equal(drag.snapshot().active, true);
	assert.equal(drag.snapshot().undoDepth, 0);

	// The bound pointer's release commits once.
	send(stage, g, 'pressup', 120, 100, 7);
	assert.equal(drag.snapshot().active, false);
	assert.equal(drag.snapshot().undoDepth, 1);
	assert.equal(g.x, 20);
	drag.dispose();
});


test('empty selection and presses outside the selection subtree do not start', () => {
	const {stage, drag} = setup();
	const g = group(100, 100, 40, 40);
	const other = rect(300, 300, 40, 40);
	stage.addChild(g, other);
	drag.setSelection([]);

	send(stage, g, 'mousedown', 100, 100);
	assert.equal(drag.snapshot().active, false);
	send(stage, g, 'pressmove', 150, 150);
	send(stage, g, 'pressup', 150, 150);
	assert.equal(g.x, 100);

	drag.setSelection([g]);
	send(stage, other, 'mousedown', 300, 300);
	assert.equal(drag.snapshot().active, false);
	send(stage, other, 'pressmove', 320, 320);
	send(stage, other, 'pressup', 320, 320);
	assert.equal(other.x, 300);
	assert.equal(g.x, 100);

	// Pressing the stage itself is not inside a selection root subtree.
	send(stage, stage, 'mousedown', 0, 0);
	assert.equal(drag.snapshot().active, false);
	drag.dispose();
});


test('invalid selection geometry throws RangeError at press without a half gesture', () => {
	// Missing bounds.
	{
		const {stage, drag} = setup();
		const bad = new DisplayObject();
		stage.addChild(bad);
		drag.setSelection([bad]);
		assertNamedError(() => send(stage, bad, 'mousedown', 1, 1), 'RangeError');
		assert.equal(drag.snapshot().active, false);
		assert.equal(bad.x, 0);
		assert.equal(drag.snapshot().undoDepth, 0);
		drag.dispose();
	}

	// Non-invertible transform (zero scale).
	{
		const {stage, drag} = setup();
		const bad = rect(0, 0, 10, 10);
		bad.scaleX = 0;
		stage.addChild(bad);
		drag.setSelection([bad]);
		assertNamedError(() => send(stage, bad, 'mousedown', 1, 1), 'RangeError');
		assert.equal(drag.snapshot().active, false);
		drag.dispose();
	}

	// Non-finite transform.
	{
		const {stage, drag} = setup();
		const bad = rect(0, 0, 10, 10);
		bad.x = Number.POSITIVE_INFINITY;
		stage.addChild(bad);
		drag.setSelection([bad]);
		assertNamedError(() => send(stage, bad, 'mousedown', 1, 1), 'RangeError');
		assert.equal(drag.snapshot().active, false);
		drag.dispose();
	}

	// One invalid root in a multi-selection aborts even when the press target
	// belongs to a valid root, and leaves the valid root untouched.
	{
		const {stage, drag} = setup();
		const good = group(0, 0, 20, 20);
		const bad = new DisplayObject();
		stage.addChild(good, bad);
		drag.setSelection([good, bad]);
		assertNamedError(() => send(stage, good, 'mousedown', 5, 5), 'RangeError');
		assert.equal(drag.snapshot().active, false);
		assert.equal(good.x, 0);
		assert.equal(drag.snapshot().undoDepth, 0);
	}
});


test('dispose restores an active gesture, removes its listeners and stops responding', () => {
	const {doc, stage, drag} = setup();
	const g = group(100, 100, 40, 40);
	stage.addChild(g);
	drag.setSelection([g]);

	send(stage, g, 'mousedown', 0, 0);
	send(stage, g, 'pressmove', 30, 10);
	assert.equal(g.x, 130);

	drag.dispose();
	assert.equal(g.x, 100); // active gesture restored, no commit
	assert.equal(drag.snapshot().active, false);
	assert.equal(drag.snapshot().undoDepth, 0);
	assert.equal(doc.listeners.keydown.length, 0);
	assert.equal(stage.hasEventListener('mousedown'), false);
	assert.equal(stage.hasEventListener('pressmove'), false);
	assert.equal(stage.hasEventListener('pressup'), false);

	// Events after disposal are ignored.
	send(stage, g, 'mousedown', 0, 0);
	send(stage, g, 'pressmove', 999, 999);
	send(stage, g, 'pressup', 999, 999);
	assert.equal(g.x, 100);
	assert.doesNotThrow(() => doc.emitKey({type: 'keydown', key: 'Escape'}));
	assert.doesNotThrow(() => drag.dispose()); // idempotent
});


test('changing selection or guides during activity cancels the gesture first', () => {
	const {stage, drag} = setup();
	const g1 = group(0, 0, 20, 20);
	const g2 = group(300, 0, 20, 20);
	const v1 = rect(50, 400, 0, 10);
	const v2 = rect(60, 420, 0, 10);
	stage.addChild(g1, g2, v1, v2);
	drag.setSelection([g1]);
	drag.setGuides([v1]);

	send(stage, g1, 'mousedown', 0, 0);
	send(stage, g1, 'pressmove', 15, 0);
	assert.equal(g1.x, 15);
	drag.setSelection([g2]); // must cancel g1's gesture
	assert.equal(g1.x, 0);
	assert.equal(drag.snapshot().active, false);
	assert.equal(drag.snapshot().undoDepth, 0);

	// Stale events for the old gesture do nothing.
	send(stage, g1, 'pressmove', 99, 0);
	send(stage, g1, 'pressup', 99, 0);
	assert.equal(g1.x, 0);

	// New selection is active for new presses.
	send(stage, g2, 'mousedown', 0, 0);
	send(stage, g2, 'pressmove', 8, 0);
	send(stage, g2, 'pressup', 8, 0);
	assert.equal(g2.x, 308);
	assert.equal(drag.snapshot().undoDepth, 1);

	// setGuides during activity also cancels.
	send(stage, g2, 'mousedown', 0, 0);
	send(stage, g2, 'pressmove', 3, 0);
	assert.equal(g2.x, 311);
	drag.setGuides([v2]);
	assert.equal(g2.x, 308); // restored to the committed position
	assert.equal(drag.snapshot().active, false);
	drag.dispose();
});


test('undo/redo cancel an active gesture before restoring one committed entry', () => {
	const {stage, drag} = setup();
	const g = group(0, 0, 20, 20);
	stage.addChild(g);
	drag.setSelection([g]);

	gestureDownMoveUp(stage, g, [[0, 0], [10, 0]]);
	assert.equal(g.x, 10);
	assert.equal(drag.snapshot().undoDepth, 1);

	// Second gesture is mid-preview at x=15 (press snapshot was x=10).
	send(stage, g, 'mousedown', 0, 0);
	send(stage, g, 'pressmove', 5, 0);
	assert.equal(g.x, 15);
	assert.equal(drag.snapshot().active, true);

	// undo cancels the pending gesture (restoring x=10) and then undoes E1 (x=0).
	assert.equal(drag.undo(), true);
	assert.equal(g.x, 0);
	assert.equal(drag.snapshot().active, false);
	assert.equal(drag.snapshot().undoDepth, 0);
	assert.equal(drag.snapshot().redoDepth, 1);

	assert.equal(drag.redo(), true);
	assert.equal(g.x, 10);
	assert.equal(drag.snapshot().undoDepth, 1);
	drag.dispose();
});


test('two consecutive drags stack separately and redo follows the commit order', () => {
	const {stage, drag} = setup();
	const g = group(0, 0, 20, 20);
	stage.addChild(g);
	drag.setSelection([g]);

	gestureDownMoveUp(stage, g, [[0, 0], [10, 0]]);
	assert.equal(g.x, 10);
	gestureDownMoveUp(stage, g, [[0, 0], [5, 0]]); // press snapshot x=10 -> x=15
	assert.equal(g.x, 15);
	assert.equal(drag.snapshot().undoDepth, 2);
	assert.equal(drag.snapshot().redoDepth, 0);

	assert.equal(drag.undo(), true);
	assert.equal(g.x, 10); // second commit reversed to its from-value
	assert.equal(drag.undo(), true);
	assert.equal(g.x, 0); // first commit reversed
	assert.equal(drag.snapshot().redoDepth, 2);

	assert.equal(drag.redo(), true);
	assert.equal(g.x, 10);
	assert.equal(drag.redo(), true);
	assert.equal(g.x, 15);
	assert.equal(drag.snapshot().undoDepth, 2);
	assert.equal(drag.snapshot().redoDepth, 0);

	// A new commit after undo clears the redo stack.
	assert.equal(drag.undo(), true); // -> 10
	assert.equal(drag.snapshot().redoDepth, 1);
	gestureDownMoveUp(stage, g, [[0, 0], [2, 0]]); // from x=10 -> 12
	assert.equal(g.x, 12);
	assert.equal(drag.snapshot().redoDepth, 0);
	assert.equal(drag.snapshot().undoDepth, 2); // old E1 plus new E3 (E2 was discarded)
	drag.dispose();
});


test('one history entry restores every object in a multi-selection and keeps sibling order', () => {
	const {stage, drag} = setup();
	const a = group(0, 0, 20, 20);
	const b = group(300, 0, 20, 20);
	const deco = rect(600, 0, 10, 10);
	stage.addChild(a, b, deco);
	const orderBefore = stage.children.slice();
	drag.setSelection([a, b]);

	gestureDownMoveUp(stage, a, [[0, 0], [8, -3]]); // press target a is in the shared selection
	assert.equal(a.x, 8);
	assert.equal(a.y, -3);
	assert.equal(b.x, 308);
	assert.equal(b.y, -3);
	assert.equal(deco.x, 600);
	assert.equal(drag.snapshot().undoDepth, 1);

	assert.equal(stage.children.length, orderBefore.length);
	for (let i = 0; i < orderBefore.length; i++) {
		assert.equal(stage.children[i], orderBefore[i]); // sibling order unchanged
	}

	assert.equal(drag.undo(), true);
	assert.equal(a.x, 0);
	assert.equal(a.y, 0);
	assert.equal(b.x, 300);
	assert.equal(b.y, 0);
	assert.equal(deco.x, 600);
	assert.equal(stage.children[0], a);
	assert.equal(stage.children[1], b);
	assert.equal(stage.children[2], deco);
	drag.dispose();
});


test('snapshot lock descriptors expose guide identity and feature names per axis', () => {
	const {stage, drag} = setup({capture: 4, release: 9});
	const g = group(100, 100, 40, 30); // x {100,120,140} y {100,115,130}
	const vx = rect(104, 500, 0, 10); // x feature 104
	const hy = rect(500, 115, 10, 0); // y feature 115 (zero height)
	stage.addChild(g, vx, hy);
	drag.setSelection([g]);
	drag.setGuides([vx, hy]);

	send(stage, g, 'mousedown', 0, 0);
	send(stage, g, 'pressmove', 0, 0); // d=0: x min 100 vs vx 104 -> dist4; y center 115 == hy 115 -> 0
	const snap = drag.snapshot();
	assert.equal(snap.active, true);
	assert.deepEqual(Object.keys(snap).sort(), ['active', 'delta', 'locks', 'redoDepth', 'undoDepth']);
	assert.ok(snap.locks.x);
	assert.deepEqual(Object.keys(snap.locks.x).sort(), ['guide', 'guideFeature', 'selectionFeature']);
	assert.equal(snap.locks.x.guide, vx);
	assert.equal(snap.locks.x.guideFeature, 'min');
	assert.equal(snap.locks.x.selectionFeature, 'min');
	assert.ok(snap.locks.y);
	assert.equal(snap.locks.y.guide, hy);
	assert.equal(snap.locks.y.guideFeature, 'min'); // zero-height box: all y features equal -> min rank
	assert.equal(snap.locks.y.selectionFeature, 'center');
	// Snapshot objects are copies: mutating them does not corrupt controller state.
	snap.locks.x.guide = null;
	snap.delta.x = 999;
	const again = drag.snapshot();
	assert.equal(again.locks.x.guide, vx);
	assert.equal(again.delta.x, 4); // snapped x displacement = 104 - 100
	send(stage, g, 'pressup', 0, 0);
	drag.dispose();
});


test('real MouseEvent instances dispatched on a child bubble to the Stage controller', () => {
	const {stage, drag} = setup();
	const g = group(0, 0, 20, 20);
	stage.addChild(g);
	drag.setSelection([g]);

	const down = new MouseEvent('mousedown', true, false, 700, 700, null, -1);
	g.dispatchEvent(down);
	assert.equal(drag.snapshot().active, true);
	const move = new MouseEvent('pressmove', true, false, 712, 705, null, -1);
	g.dispatchEvent(move);
	const snap = drag.snapshot();
	assert.deepEqual(snap.delta, {x: 12, y: 5});
	assert.equal(g.x, 12);
	assert.equal(g.y, 5);
	const up = new MouseEvent('pressup', true, false, 712, 705, null, -1);
	g.dispatchEvent(up);
	assert.equal(drag.snapshot().undoDepth, 1);
	assert.equal(drag.undo(), true);
	assert.equal(g.x, 0);
	assert.equal(g.y, 0);
	drag.dispose();
});


test('example HTML ships the controller, two nested groups, lock readout and undo/redo buttons', () => {
	const htmlPath = path.join(__dirname, '..', 'examples', 'selection-drag.html');
	const html = fs.readFileSync(htmlPath, 'utf8');
	assert.ok(html.includes('src="../src/createjs/utils/extend.js"'));
	assert.ok(html.includes('src="../src/easeljs/ui/SelectionDrag.js"'), 'example must load SelectionDrag source');
	assert.ok(html.includes('new createjs.SelectionDrag'), 'example must construct the controller');
	assert.ok(html.includes('setSelection('), 'example must configure selection');
	assert.ok(html.includes('setGuides('), 'example must configure guides');
	assert.ok(html.includes('id="undo"'), 'undo button required');
	assert.ok(html.includes('id="redo"'), 'redo button required');
	assert.ok(html.includes('id="lock-status"'), 'lock readout required');
	assert.ok(html.includes('<canvas'), 'canvas required');

	// Every source script referenced by the example must exist.
	const srcRefs = [...html.matchAll(/<script[^>]+src="([^"]+)"/g)].map((m) => m[1]);
	assert.ok(srcRefs.length >= 10, 'expected the EaselJS source script order');
	for (const ref of srcRefs) {
		const file = path.resolve(path.dirname(htmlPath), ref);
		assert.ok(fs.existsSync(file), `example script missing: ${ref}`);
	}

	// The inline application script must parse cleanly.
	const inlineScripts = [...html.matchAll(/<script(?![^>]*\bsrc=)[^>]*>([\s\S]*?)<\/script>/g)]
		.map((m) => m[1]);
	assert.ok(inlineScripts.length >= 1, 'example must contain an inline app script');
	for (const code of inlineScripts) {
		assert.doesNotThrow(() => new vm.Script(code, {filename: 'examples/selection-drag-inline.js'}));
	}
});
