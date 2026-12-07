'use strict';
const test = require('node:test');
const assert = require('node:assert');
const {loadSource} = require('../task_support/load-source.cjs');

const c = loadSource({extra:['src/easeljs/ui/SelectionDrag.js']});

const EPSILON = 1e-9;
function near(actual, expected, message) {
	assert.ok(Math.abs(actual - expected) <= EPSILON,
		(message || '') + ' expected ' + expected + ' but got ' + actual);
}

function makeStage() {
	const stage = new c.Stage(null);
	const keyListeners = {};
	const doc = {
		addEventListener(type, listener) {
			(keyListeners[type] || (keyListeners[type] = [])).push(listener);
		},
		removeEventListener(type, listener) {
			const list = keyListeners[type];
			if (!list) { return; }
			const index = list.indexOf(listener);
			if (index >= 0) { list.splice(index, 1); }
		},
		keydownCount() { return (keyListeners.keydown || []).length; },
		pressEscape() {
			for (const listener of (keyListeners.keydown || []).slice()) {
				listener({key:'Escape', keyCode:27, which:27});
			}
		}
	};
	stage.canvas = {ownerDocument:doc};
	return {stage, doc};
}

function dispatch(stage, target, type, x, y, pointerID) {
	stage._dispatchMouseEvent(target, type, true, pointerID == null ? -1 : pointerID,
		{x, y, rawX:x, rawY:y}, null);
}

function press(stage, target, x, y, pointerID) {
	dispatch(stage, target, 'mousedown', x, y, pointerID);
}
function move(stage, target, x, y, pointerID) {
	dispatch(stage, target, 'pressmove', x, y, pointerID);
}
function release(stage, target, x, y, pointerID) {
	dispatch(stage, target, 'pressup', x, y, pointerID);
}

// Axis-aligned canvas-space bounding box for an object's current bounds.
function canvasBox(obj) {
	const bounds = obj.getBounds();
	assert.ok(bounds, 'expected bounds');
	const m = obj.getConcatenatedMatrix();
	const corners = [
		[bounds.x, bounds.y],
		[bounds.x + bounds.width, bounds.y],
		[bounds.x, bounds.y + bounds.height],
		[bounds.x + bounds.width, bounds.y + bounds.height]
	];
	let minX = Infinity, minY = Infinity, maxX = -Infinity, maxY = -Infinity;
	for (const [x, y] of corners) {
		const tx = m.a * x + m.c * y + m.tx;
		const ty = m.b * x + m.d * y + m.ty;
		// A singular transform collapses to a point; keep coordinates for the assertion.
		const px = isFinite(tx) ? tx : x;
		const py = isFinite(ty) ? ty : y;
		minX = Math.min(minX, px); minY = Math.min(minY, py);
		maxX = Math.max(maxX, px); maxY = Math.max(maxY, py);
	}
	return {x:minX, y:minY, width:maxX - minX, height:maxY - minY};
}

function makeGuide(width, height, x, y) {
	const guide = new c.DisplayObject();
	guide.setBounds(0, 0, width, height);
	guide.x = x == null ? 0 : x;
	guide.y = y == null ? 0 : y;
	return guide;
}

function selectionObject(width, height, x, y) {
	const obj = new c.DisplayObject();
	obj.setBounds(0, 0, width, height);
	obj.x = x == null ? 0 : x;
	obj.y = y == null ? 0 : y;
	return obj;
}

// A guide that only matters on the x axis.
function xGuide(stage, x) {
	const guide = makeGuide(0, 10, x, 10000);
	stage.addChild(guide);
	return guide;
}

function newController(stage) {
	return new c.SelectionDrag(stage, {capture:4, release:9});
}

// Source objects live in a separate vm context, so their RangeErrors have a different
// RangeError prototype than the test realm. Assert on the error name instead.
function isRangeError(err) {
	return !!err && err.name === 'RangeError';
}
function assertRangeError(fn, message) {
	assert.throws(fn, (err) => isRangeError(err), message);
}

// --------------------------------------------------------------------------

test('snapshot reports inactive zero state and API shape', () => {
	const {stage} = makeStage();
	const sd = newController(stage);
	const snap = sd.snapshot();
	assert.equal(snap.active, false);
	assert.deepEqual(snap.delta, {x:0, y:0});
	assert.deepEqual(snap.locks, {x:null, y:null});
	assert.equal(snap.undoDepth, 0);
	assert.equal(snap.redoDepth, 0);
	for (const name of ['setSelection', 'setGuides', 'cancel', 'undo', 'redo', 'dispose', 'snapshot']) {
		assert.equal(typeof sd[name], 'function', name + ' should be a function');
	}
	// Invalid threshold configuration is rejected.
	assertRangeError(() => new c.SelectionDrag(stage, {capture:-1, release:9}));
	assertRangeError(() => new c.SelectionDrag(stage, {capture:9, release:9}));
	assertRangeError(() => new c.SelectionDrag(stage, {capture:10, release:9}));
});

test('moves the selection in canvas space and keeps local transforms', () => {
	const {stage} = makeStage();
	const obj = selectionObject(10, 6, 4, 5);
	obj.rotation = 20;
	obj.scaleX = 2;
	obj.regX = 3;
	obj.skewX = 12;
	stage.addChild(obj);
	const sd = newController(stage);
	sd.setSelection([obj]);
	assert.equal(sd.snapshot().active, false);
	press(stage, obj, 50, 40);
	// Pressing outside the selection subtree does nothing.
	const outsider = selectionObject(10, 10, 0, 0);
	stage.addChild(outsider);
	const other = newController(stage);
	other.setSelection([obj]);
	press(stage, outsider, 0, 0);
	assert.equal(other.snapshot().active, false);

	move(stage, obj, 60, 45);
	const snap = sd.snapshot();
	assert.equal(snap.active, true);
	assert.deepEqual(snap.delta, {x:10, y:5});
	near(obj.x, 14); near(obj.y, 10);
	assert.equal(obj.rotation, 20);
	assert.equal(obj.scaleX, 2);
	assert.equal(obj.regX, 3);
	assert.equal(obj.skewX, 12);
	release(stage, obj, 60, 45);
	assert.equal(sd.snapshot().active, false);
	assert.equal(sd.snapshot().undoDepth, 1);
	// Committed preview survives release.
	near(obj.x, 14); near(obj.y, 10);
});

test('empty selection does not start a gesture', () => {
	const {stage} = makeStage();
	const obj = selectionObject(10, 10, 0, 0);
	stage.addChild(obj);
	const sd = newController(stage);
	sd.setSelection([]);
	press(stage, obj, 0, 0);
	assert.equal(sd.snapshot().active, false);
	move(stage, obj, 30, 30);
	near(obj.x, 0); near(obj.y, 0);
	assert.equal(sd.snapshot().undoDepth, 0);
});

test('selection dedupes and keeps only ancestors, moving a nested group once', () => {
	const {stage} = makeStage();
	const group = new c.Container();
	group.setTransform(50, 50);
	group.setBounds(0, 0, 20, 20);
	const inner = new c.Container();
	inner.setTransform(10, 10);
	inner.setBounds(0, 0, 10, 10);
	const leaf = selectionObject(5, 5, 2, 2);
	const sibling = selectionObject(5, 5, 100, 100);
	group.addChild(sibling, inner);
	inner.addChild(leaf);
	stage.addChild(group);
	const sd = newController(stage);
	sd.setSelection([leaf, inner, group, leaf]);
	const childrenBefore = group.children.slice();
	press(stage, leaf, 0, 0); // leaf is inside the group subtree
	move(stage, leaf, 10, 5);
	near(group.x, 60); near(group.y, 55);
	near(inner.x, 10); near(inner.y, 10);
	near(leaf.x, 2); near(leaf.y, 2);
	near(sibling.x, 100); near(sibling.y, 100);
	assert.deepEqual(group.children, childrenBefore);
	release(stage, leaf, 10, 5);
	assert.equal(sd.snapshot().undoDepth, 1);
	sd.undo();
	near(group.x, 50); near(group.y, 50);
	assert.deepEqual(group.children, childrenBefore);
	assert.equal(inner.parent, group);
	assert.equal(leaf.parent, inner);
});

test('a selected descendant moves alone when it is the only selection', () => {
	const {stage} = makeStage();
	const group = new c.Container();
	group.setTransform(10, 10);
	const leaf = selectionObject(5, 5, 3, 3);
	group.addChild(leaf);
	stage.addChild(group);
	const sd = newController(stage);
	sd.setSelection([leaf]);
	press(stage, leaf, 0, 0);
	move(stage, leaf, 12, -6);
	near(leaf.x, 15); near(leaf.y, -3);
	near(group.x, 10); near(group.y, 10);
});

test('finds canvas bounds through rotation, skew, registration and negative scale', () => {
	const {stage} = makeStage();
	const parent = new c.Container();
	parent.setTransform(60, 40, 1.5, -2, 30, 15, 10, 5, 7);
	stage.addChild(parent);
	const child = selectionObject(20, 10, 3, 4);
	parent.addChild(child);
	const before = canvasBox(child);
	const guide = xGuide(stage, before.x + 2);
	const sd = newController(stage);
	sd.setSelection([child]);
	sd.setGuides([guide]);
	press(stage, child, 0, 0);
	move(stage, child, 0, 0);
	const snap = sd.snapshot();
	assert.equal(snap.locks.x.guide, guide);
	assert.equal(snap.locks.x.guideFeature, 'min');
	assert.equal(snap.locks.x.selectionFeature, 'min');
	near(snap.delta.x, 2);
	near(canvasBox(child).x, canvasBox(guide).x);
	const inv = parent.getConcatenatedMatrix().invert();
	near(child.x, 3 + inv.a * 2 + inv.c * 0);
	near(child.y, 4 + inv.b * 2 + inv.d * 0);
	assert.equal(child.rotation, 0);
	assert.equal(snap.locks.y, null);
});

test('transformMatrix objects change only tx/ty and keep their representation', () => {
	const {stage} = makeStage();
	const parent = new c.Container();
	parent.setTransform(20, 10, 0, 0, 0, 0, 0, 0, 0);
	parent.setTransform(20, 10, 1, 1);
	stage.addChild(parent);
	const obj = new c.DisplayObject();
	obj.setBounds(0, 0, 8, 7);
	obj.x = 11;
	obj.y = 12;
	obj.transformMatrix = new c.Matrix2D(2, 0.25, 0.5, -2, 4, 6);
	parent.addChild(obj);
	const a = obj.transformMatrix.a, b = obj.transformMatrix.b;
	const mtxC = obj.transformMatrix.c, d = obj.transformMatrix.d;
	const tx = obj.transformMatrix.tx, ty = obj.transformMatrix.ty;
	const sd = newController(stage);
	sd.setSelection([obj]);
	press(stage, obj, 0, 0);
	move(stage, obj, 10, 4);
	const snap = sd.snapshot();
	assert.deepEqual(snap.delta, {x:10, y:4});
	assert.equal(obj.transformMatrix.a, a);
	assert.equal(obj.transformMatrix.b, b);
	assert.equal(obj.transformMatrix.c, mtxC);
	assert.equal(obj.transformMatrix.d, d);
	near(obj.transformMatrix.tx, tx + 10);
	near(obj.transformMatrix.ty, ty + 4);
	assert.equal(obj.x, 11);
	assert.equal(obj.y, 12);
	release(stage, obj, 10, 4);
	sd.undo();
	near(obj.transformMatrix.tx, tx);
	near(obj.transformMatrix.ty, ty);
	assert.equal(obj.transformMatrix.a, a);
	assert.equal(obj.transformMatrix.b, b);
});

test('snaps at the capture threshold and stays unlocked just outside', () => {
	const {stage} = makeStage();
	const obj = selectionObject(100, 10, 0, 0);
	stage.addChild(obj);
	const guide = xGuide(stage, 200);
	const sd = newController(stage);
	sd.setSelection([obj]);
	sd.setGuides([guide]);

	press(stage, obj, 0, 0);
	move(stage, obj, 196, 0); // selection min is 4px from the guide
	const snapped = sd.snapshot();
	assert.equal(snapped.locks.x.guide, guide);
	near(snapped.delta.x, 200);
	near(obj.x, 200);
	release(stage, obj, 196, 0);
	near(obj.x, 200);

	// Start the next gesture: obj sits at x = 200 after release, so moving 195 puts the
	// selection min 5px away from the guide.
	press(stage, obj, 0, 0);
	move(stage, obj, 195, 0); // 5px away, outside capture
	const loose = sd.snapshot();
	assert.equal(loose.active, true);
	assert.equal(loose.locks.x, null);
	near(loose.delta.x, 195);
	near(obj.x, 395);
});

test('capture applies to center-to-center snapping at the exact threshold', () => {
	const {stage} = makeStage();
	const obj = selectionObject(100, 10, 0, 0);
	stage.addChild(obj);
	// A zero-size guide has identical min/center/max lines, so it is a pure center line.
	const centerLine = makeGuide(0, 0);
	centerLine.x = 56;
	centerLine.y = 10000;
	stage.addChild(centerLine);
	const sd = newController(stage);
	sd.setSelection([obj]);
	sd.setGuides([centerLine]);

	press(stage, obj, 0, 0);
	move(stage, obj, 2, 0); // selection center is 52, guide center is 56 -> exactly 4
	const snap = sd.snapshot();
	assert.ok(snap.locks.x, 'a 4px center distance is within capture');
	assert.equal(snap.locks.x.guide, centerLine);
	assert.equal(snap.locks.x.guideFeature, 'min');
	assert.equal(snap.locks.x.selectionFeature, 'center');
	near(snap.delta.x, 6);
	near(obj.x, 6);
	release(stage, obj, 2, 0);
	near(obj.x, 6);
});

test('a lock is kept until strictly past release, then may capture another guide', () => {
	const {stage} = makeStage();
	const obj = selectionObject(100, 10, 0, 0);
	stage.addChild(obj);
	const first = xGuide(stage, 0);
	const second = xGuide(stage, 13);
	const sd = newController(stage);
	sd.setSelection([obj]);
	sd.setGuides([first, second]);

	press(stage, obj, 0, 0);
	move(stage, obj, 0.5, 0);
	assert.equal(sd.snapshot().locks.x.guide, first);

	move(stage, obj, 6, 0); // closer to second, but still inside release
	assert.equal(sd.snapshot().locks.x.guide, first);
	near(sd.snapshot().delta.x, 0);

	move(stage, obj, 9, 0); // exactly at release distance is still locked
	assert.equal(sd.snapshot().locks.x.guide, first);
	near(sd.snapshot().delta.x, 0);

	move(stage, obj, 9.01, 0); // strictly greater releases and captures second
	const snap = sd.snapshot();
	assert.equal(snap.locks.x.guide, second);
	near(snap.delta.x, 13);
	near(obj.x, 13);
});

test('ties resolve by guide order, then guide feature, then selection feature', () => {
	const {stage} = makeStage();
	const obj = selectionObject(100, 10, 0, 0);
	stage.addChild(obj);
	const right = xGuide(stage, 202);
	const left = xGuide(stage, 198);
	const sd = newController(stage);

	// Equal distance: first guide in the supplied order wins.
	sd.setSelection([obj]);
	sd.setGuides([right, left]);
	press(stage, obj, 0, 0);
	move(stage, obj, 200, 0);
	assert.equal(sd.snapshot().locks.x.guide, right);
	sd.cancel();

	sd.setGuides([left, right]);
	press(stage, obj, 0, 0);
	move(stage, obj, 200, 0);
	assert.equal(sd.snapshot().locks.x.guide, left);
	sd.cancel();

	// Guide feature order: min and center tie for a zero-size selection.
	const point = selectionObject(0, 0, 2.5, 0);
	stage.addChild(point);
	const wideGuide = makeGuide(10, 10, 0, 10000);
	stage.addChild(wideGuide);
	sd.setSelection([point]);
	sd.setGuides([wideGuide]);
	press(stage, point, 0, 0);
	move(stage, point, 0, 0);
	const guideTie = sd.snapshot().locks.x;
	assert.equal(guideTie.guide, wideGuide);
	assert.equal(guideTie.guideFeature, 'min');
	assert.equal(guideTie.selectionFeature, 'min');
	near(sd.snapshot().delta.x, -2.5);
	sd.cancel();

	// Selection feature order: min and center tie, min is preferred.
	const obj2 = selectionObject(10, 0, 0, 0);
	stage.addChild(obj2);
	const pointGuide = xGuide(stage, 2.5);
	sd.setSelection([obj2]);
	sd.setGuides([pointGuide]);
	press(stage, obj2, 0, 0);
	move(stage, obj2, 0, 0);
	const selectedTie = sd.snapshot().locks.x;
	assert.equal(selectedTie.guideFeature, 'min');
	assert.equal(selectedTie.selectionFeature, 'min');
	near(sd.snapshot().delta.x, 2.5);
});

test('guides are ordered after deduping and invalid guides are skipped', () => {
	const {stage} = makeStage();
	const group = new c.Container();
	group.setTransform(100, 100);
	group.setBounds(0, 0, 20, 20);
	const child = selectionObject(5, 5, 2, 2);
	group.addChild(child);
	stage.addChild(group);

	const hiddenWrapper = new c.Container();
	hiddenWrapper.visible = false;
	stage.addChild(hiddenWrapper);
	const hiddenGuide = makeGuide(0, 10, 100, 10000);
	hiddenWrapper.addChild(hiddenGuide);

	const alphaWrapper = new c.Container();
	alphaWrapper.alpha = 0;
	stage.addChild(alphaWrapper);
	const alphaGuide = makeGuide(0, 10, 100, 10000);
	alphaWrapper.addChild(alphaGuide);

	const invisibleGuide = makeGuide(0, 10, 100, 10000);
	invisibleGuide.visible = false;
	stage.addChild(invisibleGuide);

	const offStageGuide = makeGuide(0, 10, 100, 10000); // never added to the stage

	const noBoundsGuide = new c.DisplayObject(); // no bounds -> skipped
	stage.addChild(noBoundsGuide);

	const infiniteBoundsGuide = makeGuide(0, 0, 100, 10000);
	infiniteBoundsGuide.getBounds = function() { return {x:Infinity, y:0, width:10, height:10}; };
	stage.addChild(infiniteBoundsGuide);

	const singularGuide = makeGuide(0, 0, 100, 10000);
	singularGuide.transformMatrix = new c.Matrix2D(0, 0, 0, 0, 100, 10000);
	stage.addChild(singularGuide);

	const validGuide = makeGuide(0, 10, 102, 10000);
	stage.addChild(validGuide);

	const sd = newController(stage);
	sd.setSelection([group, child]); // child is dropped, group is the root
	sd.setGuides([hiddenGuide, hiddenGuide, alphaGuide, invisibleGuide, offStageGuide,
		noBoundsGuide, infiniteBoundsGuide, singularGuide, group, child, validGuide]);

	press(stage, child, 0, 0);
	move(stage, child, 0, 0);
	const snap = sd.snapshot();
	assert.ok(snap.locks.x, 'the valid guide should lock');
	assert.equal(snap.locks.x.guide, validGuide);
	near(snap.delta.x, 2);
	near(canvasBox(group).x, 102);
	sd.cancel();

	// With only invalid guides there is no lock and no throw.
	sd.setGuides([hiddenGuide, alphaGuide, invisibleGuide, offStageGuide,
		noBoundsGuide, infiniteBoundsGuide, singularGuide, group, child]);
	press(stage, child, 0, 0);
	move(stage, child, 2, 0);
	assert.equal(sd.snapshot().locks.x, null);
	near(sd.snapshot().delta.x, 2);
});

test('binds the press pointer and ignores other pointers and extra presses', () => {
	const {stage} = makeStage();
	const obj = selectionObject(20, 10, 0, 0);
	stage.addChild(obj);
	const sd = newController(stage);
	sd.setSelection([obj]);

	press(stage, obj, 0, 0, 7);
	assert.equal(sd.snapshot().active, true);
	move(stage, obj, 50, 50, 3); // other pointer
	near(obj.x, 0); near(obj.y, 0);
	press(stage, obj, 0, 0, 9); // extra press while active
	assert.equal(sd.snapshot().active, true);
	move(stage, obj, 10, 5, 7);
	near(obj.x, 10); near(obj.y, 5);
	release(stage, obj, 10, 5, 3); // other pointer's release
	assert.equal(sd.snapshot().active, true);
	release(stage, obj, 10, 5, 7);
	assert.equal(sd.snapshot().active, false);
	assert.equal(sd.snapshot().undoDepth, 1);
});

test('a press without movement commits no history', () => {
	const {stage} = makeStage();
	const obj = selectionObject(20, 10, 0, 0);
	stage.addChild(obj);
	const sd = newController(stage);
	sd.setSelection([obj]);
	press(stage, obj, 0, 0);
	release(stage, obj, 0, 0);
	assert.equal(sd.snapshot().undoDepth, 0);
	assert.equal(sd.snapshot().redoDepth, 0);
	near(obj.x, 0); near(obj.y, 0);
});

test('cancel and Escape restore the press snapshot without history', () => {
	const {stage, doc} = makeStage();
	const obj = selectionObject(20, 10, 0, 0);
	stage.addChild(obj);
	const sd = newController(stage);
	sd.setSelection([obj]);

	press(stage, obj, 0, 0);
	move(stage, obj, 15, 6);
	assert.equal(sd.snapshot().active, true);
	sd.cancel();
	assert.equal(sd.snapshot().active, false);
	assert.deepEqual(sd.snapshot().delta, {x:0, y:0});
	near(obj.x, 0); near(obj.y, 0);
	assert.equal(sd.snapshot().undoDepth, 0);
	// Stale move/release from the cancelled gesture must not restart or commit.
	move(stage, obj, 80, 80);
	release(stage, obj, 80, 80);
	near(obj.x, 0); near(obj.y, 0);
	assert.equal(sd.snapshot().active, false);
	assert.equal(sd.snapshot().undoDepth, 0);

	// Escape on the canvas owner document has the same effect.
	press(stage, obj, 0, 0);
	move(stage, obj, 30, 12);
	near(obj.x, 30);
	doc.pressEscape();
	assert.equal(sd.snapshot().active, false);
	near(obj.x, 0); near(obj.y, 0);
	assert.equal(sd.snapshot().undoDepth, 0);
	move(stage, obj, 70, 70);
	release(stage, obj, 70, 70);
	near(obj.x, 0);
	assert.equal(sd.snapshot().undoDepth, 0);
});

test('changing selection or guides mid-gesture cancels first', () => {
	const {stage} = makeStage();
	const a = selectionObject(10, 10, 0, 0);
	const b = selectionObject(10, 10, 100, 0);
	stage.addChild(a, b);
	const sd = newController(stage);
	sd.setSelection([a]);
	sd.setGuides([b]);

	press(stage, a, 0, 0);
	move(stage, a, 12, 4);
	near(a.x, 12);
	sd.setGuides([]);
	assert.equal(sd.snapshot().active, false);
	near(a.x, 0); near(a.y, 0);
	assert.equal(sd.snapshot().undoDepth, 0);

	press(stage, a, 0, 0);
	move(stage, a, 7, 3);
	near(a.x, 7);
	sd.setSelection([]);
	assert.equal(sd.snapshot().active, false);
	near(a.x, 0); near(a.y, 0);
	assert.equal(sd.snapshot().undoDepth, 0);
});

test('two consecutive drags each commit once and undo/redo walk both', () => {
	const {stage} = makeStage();
	const obj = selectionObject(20, 10, 0, 0);
	stage.addChild(obj);
	const sd = newController(stage);
	sd.setSelection([obj]);

	press(stage, obj, 0, 0);
	move(stage, obj, 10, 5);
	release(stage, obj, 10, 5);
	near(obj.x, 10); near(obj.y, 5);
	assert.equal(sd.snapshot().undoDepth, 1);
	assert.equal(sd.snapshot().redoDepth, 0);

	press(stage, obj, 0, 0);
	move(stage, obj, 20, 15);
	release(stage, obj, 20, 15);
	near(obj.x, 30); near(obj.y, 20);
	assert.equal(sd.snapshot().undoDepth, 2);

	assert.equal(sd.undo(), true);
	near(obj.x, 10); near(obj.y, 5);
	assert.equal(sd.snapshot().undoDepth, 1);
	assert.equal(sd.snapshot().redoDepth, 1);

	assert.equal(sd.undo(), true);
	near(obj.x, 0); near(obj.y, 0);
	assert.equal(sd.snapshot().undoDepth, 0);
	assert.equal(sd.snapshot().redoDepth, 2);
	assert.equal(sd.undo(), false);

	assert.equal(sd.redo(), true);
	near(obj.x, 10); near(obj.y, 5);
	assert.equal(sd.redo(), true);
	near(obj.x, 30); near(obj.y, 20);
	assert.equal(sd.redo(), false);

	// A fresh commit clears the redo stack.
	sd.undo();
	near(obj.x, 10);
	assert.equal(sd.snapshot().redoDepth, 1);
	press(stage, obj, 0, 0);
	move(stage, obj, 7, 3);
	release(stage, obj, 7, 3);
	near(obj.x, 17); near(obj.y, 8);
	assert.equal(sd.snapshot().redoDepth, 0);
	assert.equal(sd.snapshot().undoDepth, 2);
});

test('undo and redo cancel an active gesture before restoring history', () => {
	const {stage} = makeStage();
	const obj = selectionObject(20, 10, 0, 0);
	stage.addChild(obj);
	const sd = newController(stage);
	sd.setSelection([obj]);

	press(stage, obj, 0, 0);
	move(stage, obj, 10, 5);
	release(stage, obj, 10, 5);
	near(obj.x, 10);

	press(stage, obj, 0, 0);
	move(stage, obj, 5, 5);
	near(obj.x, 15);
	assert.equal(sd.snapshot().active, true);
	assert.equal(sd.undo(), true);
	assert.equal(sd.snapshot().active, false);
	near(obj.x, 0); near(obj.y, 0);
	assert.equal(sd.snapshot().undoDepth, 0);
	assert.equal(sd.snapshot().redoDepth, 1);

	assert.equal(sd.redo(), true);
	near(obj.x, 10);
	press(stage, obj, 0, 0);
	move(stage, obj, 5, 5);
	near(obj.x, 15);
	assert.equal(sd.redo(), false);
	assert.equal(sd.snapshot().active, false);
	near(obj.x, 10);
});

test('undo restores transformMatrix entries as well as property transforms', () => {
	const {stage} = makeStage();
	const plain = selectionObject(10, 10, 5, 5);
	const matrixObj = new c.DisplayObject();
	matrixObj.setBounds(0, 0, 10, 10);
	matrixObj.transformMatrix = new c.Matrix2D(1, 0.2, 0.3, 1, 20, 30);
	stage.addChild(plain, matrixObj);
	const sd = newController(stage);
	sd.setSelection([plain, matrixObj]);

	press(stage, matrixObj, 0, 0);
	move(stage, matrixObj, 10, 5);
	release(stage, matrixObj, 10, 5);
	near(plain.x, 15); near(plain.y, 10);
	near(matrixObj.transformMatrix.tx, 30);
	near(matrixObj.transformMatrix.ty, 35);
	assert.equal(sd.undo(), true);
	near(plain.x, 5); near(plain.y, 5);
	near(matrixObj.transformMatrix.tx, 20);
	near(matrixObj.transformMatrix.ty, 30);
	assert.equal(matrixObj.transformMatrix.a, 1);
	assert.equal(matrixObj.transformMatrix.b, 0.2);
	assert.equal(matrixObj.transformMatrix.c, 0.3);
	assert.equal(matrixObj.transformMatrix.d, 1);
	assert.equal(sd.redo(), true);
	near(plain.x, 15);
	near(matrixObj.transformMatrix.tx, 30);
});

test('invalid selections throw RangeError before a gesture starts', () => {
	const {stage} = makeStage();
	const sd = newController(stage);

	// No bounds at all.
	const noBounds = new c.DisplayObject();
	stage.addChild(noBounds);
	sd.setSelection([noBounds]);
	assertRangeError(() => press(stage, noBounds, 0, 0));
	assert.equal(sd.snapshot().active, false);
	near(noBounds.x, 0); near(noBounds.y, 0);
	move(stage, noBounds, 50, 50);
	near(noBounds.x, 0);
	assert.equal(sd.snapshot().undoDepth, 0);

	// Non-finite bounds.
	const badBounds = selectionObject(10, 10, 0, 0);
	badBounds.getBounds = function() { return {x:0, y:0, width:Infinity, height:10}; };
	stage.addChild(badBounds);
	sd.setSelection([badBounds]);
	assertRangeError(() => press(stage, badBounds, 0, 0));
	assert.equal(sd.snapshot().active, false);
	move(stage, badBounds, 50, 50);
	near(badBounds.x, 0);

	// Non-finite transform.
	const badTransform = selectionObject(10, 10, 0, 0);
	badTransform.x = Infinity;
	stage.addChild(badTransform);
	sd.setSelection([badTransform]);
	assertRangeError(() => press(stage, badTransform, 0, 0));
	assert.equal(sd.snapshot().active, false);
	assert.equal(badTransform.x, Infinity);

	// Singular object transform.
	const singular = selectionObject(10, 10, 0, 0);
	singular.transformMatrix = new c.Matrix2D(0, 0, 0, 0, 0, 0);
	stage.addChild(singular);
	sd.setSelection([singular]);
	assertRangeError(() => press(stage, singular, 0, 0));
	assert.equal(sd.snapshot().active, false);

	// Singular parent transform, even though the selected object's own matrix is fine.
	const parent = new c.Container();
	parent.transformMatrix = new c.Matrix2D(0, 0, 0, 0, 0, 0);
	stage.addChild(parent);
	const child = selectionObject(10, 10, 0, 0);
	parent.addChild(child);
	sd.setSelection([child]);
	assertRangeError(() => press(stage, child, 0, 0));
	assert.equal(sd.snapshot().active, false);
	near(child.x, 0);
});

test('dispose removes listeners, cancels, and stops responding', () => {
	const {stage, doc} = makeStage();
	const obj = selectionObject(20, 10, 0, 0);
	stage.addChild(obj);
	const sd = newController(stage);
	sd.setSelection([obj]);
	assert.ok(doc.keydownCount() > 0);

	press(stage, obj, 0, 0);
	move(stage, obj, 12, 4);
	near(obj.x, 12);
	sd.dispose();
	assert.equal(sd.snapshot().active, false);
	near(obj.x, 0); near(obj.y, 0);
	assert.equal(sd.snapshot().undoDepth, 0);
	assert.equal(doc.keydownCount(), 0);

	press(stage, obj, 0, 0);
	move(stage, obj, 20, 20);
	release(stage, obj, 20, 20);
	near(obj.x, 0); near(obj.y, 0);
	assert.equal(sd.snapshot().active, false);
	assert.equal(sd.snapshot().undoDepth, 0);
	assert.equal(sd.undo(), false);
});
