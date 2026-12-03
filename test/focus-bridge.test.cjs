"use strict";

const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");
const {runtime} = require("../task_support/runtime.cjs");

// Builds a fresh deterministic DOM + EaselJS runtime and a caller-owned host
// container. Every test gets an isolated VM context so registries and DOM
// state never leak between cases.
function harness() {
	const rt = runtime();
	const {createjs: c, document, canvas, stage} = rt;
	const host = document.createElement("div");
	host.id = "focus-host";
	document.body.appendChild(host);
	const bridge = new c.FocusBridge(stage, host);
	const buttonsByLabel = () => {
		const map = new Map();
		for (const el of host.children) { map.set(el.getAttribute("aria-label"), el); }
		return map;
	};
	return {c, document, canvas, stage, host, bridge, buttonsByLabel};
}

function approx(actual, expected, tol = 1e-6) {
	return Math.abs(actual - expected) <= tol;
}
function assertCorner(got, x, y, tol = 1e-6) {
	assert.ok(got, "corner exists");
	assert.ok(approx(got.x, x, tol), `corner.x ${got.x} ≈ ${x}`);
	assert.ok(approx(got.y, y, tol), `corner.y ${got.y} ≈ ${y}`);
}

// Snapshot records/members are arrays created inside the EaselJS VM realm,
// so Node's strict deepEqual (Node 26) rejects them against main-realm array
// literals even when every reference is identical. Compare identities and
// primitives element-wise instead.
function assertOwners(records, expected) {
	assert.equal(records.length, expected.length);
	for (let i = 0; i < expected.length; i++) {
		assert.equal(records[i].owner, expected[i], `owner[${i}] identity`);
	}
}
function assertMembers(record, expected) {
	assert.equal(record.members.length, expected.length);
	for (let i = 0; i < expected.length; i++) {
		assert.equal(record.members[i], expected[i], `member[${i}] identity/order`);
	}
}
function assertLabels(records, expected) {
	assert.equal(records.length, expected.length);
	for (let i = 0; i < expected.length; i++) {
		assert.equal(records[i].label, expected[i], `label[${i}]`);
	}
}
function assertButtonLabels(host, expected) {
	assert.equal(host.children.length, expected.length);
	for (let i = 0; i < expected.length; i++) {
		assert.equal(host.children[i].getAttribute("aria-label"), expected[i], `button order[${i}]`);
	}
}

// Drives the real Stage pointer-down path exactly like task_support/baseline.cjs:
// seed the primary pointer data in Stage coordinates and invoke the private
// handler, which runs the unchanged Container/Stage hit resolution and the
// bubbling mousedown dispatch.
function pointerDown(stage, x, y) {
	const data = stage._getPointerData(-1);
	Object.assign(data, {x, y, rawX: x, rawY: y, inBounds: true});
	stage._handlePointerDown(-1, {preventDefault() {}}, null, null);
}

function dispatchKey(el, key, extra) {
	const evt = Object.assign({type: "keydown", key}, extra || {});
	el.dispatchEvent(evt);
	return evt;
}

test("FocusBridge exposes the API and publishes ordered owner records with viewport corners", () => {
	const h = harness();
	const {c, document, canvas, stage, host, bridge} = h;
	assert.equal(typeof c.FocusBridge, "function");
	assert.equal(canvas.getAttribute("tabindex"), "0");

	const o1 = new c.Shape(); o1.x = 50; o1.y = 60;
	o1.graphics.beginFill("#f00").drawRect(0, 0, 40, 20);
	const o2 = new c.Shape(); o2.x = 200; o2.y = 80;
	o2.graphics.beginFill("#0f0").drawRect(0, 0, 30, 30);
	const o3 = new c.Shape(); o3.x = 300; o3.y = 200;
	o3.graphics.beginFill("#00f").drawRect(0, 0, 10, 10);
	stage.addChild(o1, o2, o3);

	bridge.register(o1, {label: "One", rect: {x: 0, y: 0, width: 40, height: 20}});
	bridge.register(o2, {label: "Two", rect: {x: 0, y: 0, width: 30, height: 30}});
	bridge.register(o3, {label: "Three", rect: {x: 0, y: 0, width: 10, height: 10}});
	bridge.sync();

	const snap = bridge.snapshot();
	assert.equal(snap.intent, null);
	assert.equal(snap.activeOwner, null);
	assert.equal(snap.records.length, 3);
	assertOwners(snap.records, [o1, o2, o3]);
	assertLabels(snap.records, ["One", "Two", "Three"]);
	for (const r of snap.records) {
		assert.equal(r.members.length, 1);
		assert.equal(r.members[0], r.owner);
		assert.equal(r.corners.length, 4);
	}
	// Mock canvas rect defaults to left=20, top=30, 400x300 and the backing
	// store is 400x300, so Stage coords map 1:1 plus the (20,30) offset.
	assertCorner(snap.records[0].corners[0], 70, 90);   // TL (50,60)
	assertCorner(snap.records[0].corners[1], 110, 90);  // TR (90,60)
	assertCorner(snap.records[0].corners[2], 110, 110); // BR (90,80)
	assertCorner(snap.records[0].corners[3], 70, 110);  // BL (50,80)
	assertCorner(snap.records[1].corners[0], 220, 110); // (200,80)+offset
	assertCorner(snap.records[2].corners[2], 330, 240); // (310,210)+offset

	assert.equal(host.children.length, 3);
	const [b1, b2, b3] = host.children;
	assert.equal(b1.tagName, "BUTTON");
	assert.equal(b1.tabIndex, 0);
	assert.equal(b1.getAttribute("tabindex"), "0");
	assert.equal(b1.getAttribute("aria-label"), "One");
	assert.equal(b1.style.position, "fixed");
	assert.equal(b1.style.pointerEvents, "none");
	assert.equal(b1.style.background, "transparent");
	assert.equal(b1.style.transformOrigin, "0 0");
	assert.equal(b1.style.width, "40px");
	assert.equal(b1.style.height, "20px");
	assert.equal(b1.style.transform, "matrix(1,0,0,1,70,90)");
	assert.equal(b2.getAttribute("aria-label"), "Two");
	assert.equal(b3.getAttribute("aria-label"), "Three");

	// Re-registering updates configuration but keeps first-registration order
	// and the same persistent DOM node.
	const oldB2 = b2;
	bridge.register(o2, {label: "Two Updated", rect: {x: 5, y: 5, width: 30, height: 30}});
	bridge.sync();
	const snap2 = bridge.snapshot();
	assertOwners(snap2.records, [o1, o2, o3]);
	assert.equal(snap2.records[1].label, "Two Updated");
	assert.equal(host.children[1], oldB2);
	assert.equal(oldB2.getAttribute("aria-label"), "Two Updated");
	assert.equal(oldB2.style.width, "30px");

	assert.throws(() => bridge.register(o1, {label: "   ", rect: {x: 0, y: 0, width: 1, height: 1}}), /non-empty label/);
	assert.throws(() => bridge.register(o1, {label: "X", rect: {x: 0, y: 0, width: 0, height: 1}}), /positive/);
	assert.throws(() => bridge.register(o1, {label: "X", rect: {x: 0, y: 0, width: -2, height: 1}}), /positive/);
	assert.throws(() => bridge.register(o1, {label: "X", rect: {x: 0, y: 0, width: NaN, height: 1}}), /finite/);
	assert.throws(() => bridge.register(stage, {label: "Stage", rect: {x: 0, y: 0, width: 1, height: 1}}), /Stage itself/);

	// unregister removes the record and proxy; unregistering twice is false.
	assert.equal(bridge.unregister(o3), true);
	bridge.sync();
	assert.equal(bridge.snapshot().records.length, 2);
	assert.equal(host.children.length, 2);
	assert.equal(bridge.unregister(o3), false);
});

test("merging with mouseChildren=false groups members; expanding restores the same proxy and focus", () => {
	const h = harness();
	const {c, document, stage, host, bridge, buttonsByLabel} = h;

	const group = new c.Container();
	const a = new c.Shape(); a.graphics.beginFill("#f00").drawRect(0, 0, 20, 20); a.x = 10; a.y = 10;
	const b = new c.Shape(); b.graphics.beginFill("#0f0").drawRect(0, 0, 20, 20); b.x = 50; b.y = 10;
	group.addChild(a, b);
	stage.addChild(group);

	// Registration order is deliberately child, child, owner.
	bridge.register(a, {label: "Alpha", rect: {x: 0, y: 0, width: 20, height: 20}});
	bridge.register(b, {label: "Bravo", rect: {x: 0, y: 0, width: 20, height: 20}});
	bridge.register(group, {label: "Panel", rect: {x: 0, y: 0, width: 90, height: 40}});
	bridge.sync();

	let buttons = buttonsByLabel();
	const alphaBtn = buttons.get("Alpha");
	const bravoBtn = buttons.get("Bravo");
	const panelBtn = buttons.get("Panel");
	assertButtonLabels(host, ["Alpha", "Bravo", "Panel"]);

	// Collapse the synthetic click target: the group becomes the boundary owner.
	group.mouseChildren = false;
	bridge.sync();

	let snap = bridge.snapshot();
	assert.equal(snap.records.length, 1);
	const rec = snap.records[0];
	assert.equal(rec.owner, group);
	assertMembers(rec, [a, b, group]); // includes owner, registration order
	assert.equal(rec.label, "Panel"); // owner label/rect win, no label concatenation
	assertCorner(rec.corners[0], 20, 30);
	assertCorner(rec.corners[1], 110, 30);
	assertCorner(rec.corners[2], 110, 70);
	assertCorner(rec.corners[3], 20, 70);
	assert.equal(host.children.length, 1);
	assert.equal(host.children[0], panelBtn);
	assert.equal(alphaBtn.parentNode, null); // merged proxy leaves host...
	assert.equal(bravoBtn.parentNode, null); // ...but the nodes are retained

	// Intent stays the atomic child; focus lands on the owner's proxy.
	assert.equal(bridge.focus(a), true);
	snap = bridge.snapshot();
	assert.equal(snap.intent, a);
	assert.equal(snap.activeOwner, group);
	assert.equal(document.activeElement, panelBtn);

	assert.equal(bridge.focus(b), true);
	assert.equal(bridge.snapshot().intent, b);
	assert.equal(document.activeElement, panelBtn);

	// Expand again: child proxies reappear as the SAME DOM nodes and focus
	// automatically returns to the atomic intent's proxy.
	group.mouseChildren = true;
	bridge.sync();
	snap = bridge.snapshot();
	assertOwners(snap.records, [a, b, group]);
	assertButtonLabels(host, ["Alpha", "Bravo", "Panel"]);
	assert.equal(host.children[0], alphaBtn);
	assert.equal(host.children[1], bravoBtn);
	assert.equal(document.activeElement, bravoBtn); // intent was b

	// Round-trip through merge/expand for a again.
	assert.equal(bridge.focus(a), true);
	assert.equal(document.activeElement, alphaBtn);
	group.mouseChildren = false;
	bridge.sync();
	assert.equal(document.activeElement, panelBtn);
	assert.equal(bridge.snapshot().intent, a);
	group.mouseChildren = true;
	bridge.sync();
	assert.equal(document.activeElement, alphaBtn);
	assert.equal(host.children[0], alphaBtn);
});

test("validity is judged along the whole Stage->object path", () => {
	const h = harness();
	const {c, stage, host, bridge} = h;

	const good = new c.Shape(); good.x = 10; good.y = 10;
	const hidden = new c.Shape(); hidden.visible = false;
	const zeroAlpha = new c.Shape(); zeroAlpha.alpha = 0;
	const mouseOff = new c.Shape(); mouseOff.mouseEnabled = false;
	const zeroScale = new c.Shape(); zeroScale.scaleX = 0;
	const infinite = new c.Shape(); infinite.scaleX = Infinity;
	const detached = new c.Shape();
	const fadedParent = new c.Container(); fadedParent.alpha = 0;
	const parentChild = new c.Shape(); fadedParent.addChild(parentChild);

	stage.addChild(good, hidden, zeroAlpha, mouseOff, zeroScale, infinite, detached, fadedParent);
	stage.removeChild(detached);

	bridge.register(good, {label: "good", rect: {x: 0, y: 0, width: 10, height: 10}});
	bridge.register(hidden, {label: "hidden", rect: {x: 0, y: 0, width: 10, height: 10}});
	bridge.register(zeroAlpha, {label: "zeroAlpha", rect: {x: 0, y: 0, width: 10, height: 10}});
	bridge.register(mouseOff, {label: "mouseOff", rect: {x: 0, y: 0, width: 10, height: 10}});
	bridge.register(zeroScale, {label: "zeroScale", rect: {x: 0, y: 0, width: 10, height: 10}});
	bridge.register(infinite, {label: "infinite", rect: {x: 0, y: 0, width: 10, height: 10}});
	bridge.register(detached, {label: "detached", rect: {x: 0, y: 0, width: 10, height: 10}});
	bridge.register(parentChild, {label: "parentChild", rect: {x: 0, y: 0, width: 10, height: 10}});
	bridge.sync();

	let snap = bridge.snapshot();
	assert.equal(snap.records.length, 1);
	assert.equal(snap.records[0].owner, good);
	assert.equal(host.children.length, 1);
	const goodBtn = host.children[0];
	assert.equal(goodBtn.getAttribute("aria-label"), "good");

	// Invalidating the last valid owner removes its proxy from the host.
	good.visible = false;
	bridge.sync();
	assert.equal(bridge.snapshot().records.length, 0);
	assert.equal(host.children.length, 0);
	assert.equal(goodBtn.parentNode, null);

	// Restoring validity reuses the same node.
	good.visible = true;
	bridge.sync();
	assert.equal(bridge.snapshot().records.length, 1);
	assert.equal(host.children[0], goodBtn);
});

test("rotated / skewed / negatively scaled / registered rects map to the exact quad and CSS affine", () => {
	const h = harness();
	const {c, canvas, stage, host, bridge} = h;

	const rot = new c.Container();
	rot.x = 100; rot.y = 100; rot.rotation = 90;
	stage.addChild(rot);
	bridge.register(rot, {label: "Rot90", rect: {x: 0, y: 0, width: 50, height: 40}});
	bridge.sync();

	// Rot90 is checked against the mock canvas default rect (offset 20,30,
	// 1:1 pixel mapping).
	let byLabel = h.buttonsByLabel();
	let snap = bridge.snapshot();
	const rotRec = snap.records.find(r => r.label === "Rot90");
	// Hand-computed 90-degree clockwise quad with the mock viewport offset.
	assertCorner(rotRec.corners[0], 120, 130, 1e-5); // local (0,0) -> stage (100,100)
	assertCorner(rotRec.corners[1], 120, 180, 1e-5); // local (50,0) -> stage ~(100,150)
	assertCorner(rotRec.corners[2], 80, 180, 1e-5);  // local (50,40) -> stage ~(60,150)
	assertCorner(rotRec.corners[3], 80, 130, 1e-5);  // local (0,40) -> stage (60,100)
	const rotBtn = byLabel.get("Rot90");
	const rotM = parseMatrix(rotBtn.style.transform);
	assert.ok(rotM);
	const rotCssCorners = cssBoxCorners(rotM, 50, 40);
	for (let i = 0; i < 4; i++) {
		assertCorner(rotCssCorners[i], rotRec.corners[i].x, rotRec.corners[i].y, 1e-6);
	}

	// The full-transform object is checked with a canvas that is CSS-scaled
	// (200x150) and offset by (100,200) in the viewport while its backing
	// store stays 400x300.
	const full = new c.Container();
	full.setTransform(100, 100, -2, 1.5, 30, 10, -5, 25, 15);
	stage.addChild(full);
	bridge.register(full, {label: "Full", rect: {x: 0, y: 0, width: 50, height: 40}});
	canvas.rect = {left: 100, top: 200, right: 300, bottom: 350, width: 200, height: 150};
	bridge.sync();

	byLabel = h.buttonsByLabel();
	snap = bridge.snapshot();
	const fullRec = snap.records.find(r => r.label === "Full");
	const localPts = [[0, 0], [50, 0], [50, 40], [0, 40]];
	for (let i = 0; i < 4; i++) {
		const p = full.localToGlobal(localPts[i][0], localPts[i][1]);
		const expectedX = 100 + p.x * 0.5;
		const expectedY = 200 + p.y * 0.5;
		assertCorner(fullRec.corners[i], expectedX, expectedY, 1e-6);
	}
	const fullBtn = byLabel.get("Full");
	const fullM = parseMatrix(fullBtn.style.transform);
	assert.ok(fullM);
	// Negative scale must survive in the affine (determinant sign flip).
	assert.ok(fullM[0] * fullM[3] - fullM[1] * fullM[2] !== 0);
	const fullCssCorners = cssBoxCorners(fullM, 50, 40);
	for (let i = 0; i < 4; i++) {
		assertCorner(fullCssCorners[i], fullRec.corners[i].x, fullRec.corners[i].y, 1e-6);
	}
	// The proxy is never an axis-aligned box approximation: its transform
	// contains meaningful shear/rotation coefficients.
	assert.ok(Math.abs(fullM[1]) > 1e-6 || Math.abs(fullM[2]) > 1e-6);
});

test("a non-null hitArea Container is the subtree boundary and matches Stage hit resolution", () => {
	const h = harness();
	const {c, stage, bridge} = h;

	const ha = new c.Container();
	ha.x = 20; ha.y = 30;
	const hitShape = new c.Shape();
	hitShape.graphics.beginFill("#000").drawRect(0, 0, 100, 60);
	ha.hitArea = hitShape;
	const kid = new c.Shape();
	kid.x = 5; kid.y = 5;
	kid.graphics.beginFill("#fff").drawRect(0, 0, 40, 30);
	ha.addChild(kid);
	stage.addChild(ha);

	bridge.register(kid, {label: "Kid", rect: {x: 0, y: 0, width: 40, height: 30}});
	bridge.register(ha, {label: "HitAreaGroup", rect: {x: 0, y: 0, width: 100, height: 60}});
	bridge.sync();

	const snap = bridge.snapshot();
	assert.equal(snap.records.length, 1);
	const rec = snap.records[0];
	assert.equal(rec.owner, ha);
	assertMembers(rec, [kid, ha]);
	assert.equal(rec.label, "HitAreaGroup");
	assertCorner(rec.corners[0], 40, 60);
	assertCorner(rec.corners[2], 140, 120);

	// The unchanged EaselJS hit path returns the hitArea container itself.
	const center = ha.localToGlobal(50, 30);
	assert.equal(stage.getObjectUnderPoint(center.x, center.y, 2), ha);
	const kidSpot = ha.localToGlobal(25, 20);
	assert.equal(stage.getObjectUnderPoint(kidSpot.x, kidSpot.y, 2), ha);
});

test("Stage bubbling mousedown sets intent from the real hit target; unregistered targets do not steal focus", () => {
	const h = harness();
	const {c, document, stage, host, bridge} = h;

	const panel = new c.Container();
	const panelShape = new c.Shape();
	panelShape.graphics.beginFill("#369").drawRect(0, 0, 120, 60);
	panel.addChild(panelShape);
	panel.mouseChildren = false;
	stage.addChild(panel);
	const panelDowns = [];
	panel.addEventListener("mousedown", e => panelDowns.push(e.target));

	bridge.register(panelShape, {label: "PanelInner", rect: {x: 0, y: 0, width: 120, height: 60}});
	bridge.register(panel, {label: "Panel", rect: {x: 0, y: 0, width: 120, height: 60}});
	bridge.sync();
	const panelBtn = host.children[0];
	assert.equal(panelBtn.getAttribute("aria-label"), "Panel");

	// Real Stage pointer down over the merged panel -> EaselJS target is panel.
	pointerDown(stage, 60, 30);
	assert.deepEqual(panelDowns, [panel]);
	let snap = bridge.snapshot();
	assert.equal(snap.intent, panel);
	assert.equal(snap.activeOwner, panel);
	assert.equal(document.activeElement, panelBtn);

	// An unregistered decoy shape receives the pointer event but must not
	// change either focus identity.
	const decoy = new c.Shape();
	decoy.y = 200;
	decoy.graphics.beginFill("#ccc").drawRect(0, 0, 40, 40);
	const decoyDowns = [];
	decoy.addEventListener("mousedown", e => decoyDowns.push(e.target));
	stage.addChild(decoy);
	pointerDown(stage, 20, 220);
	assert.deepEqual(decoyDowns, [decoy]);
	snap = bridge.snapshot();
	assert.equal(snap.intent, panel);
	assert.equal(snap.activeOwner, panel);
	assert.equal(document.activeElement, panelBtn);

	// A directly registered leaf under the pointer becomes its own intent.
	const leaf = new c.Shape();
	leaf.x = 300; leaf.y = 200;
	leaf.graphics.beginFill("#9c3").drawRect(0, 0, 50, 30);
	stage.addChild(leaf);
	bridge.register(leaf, {label: "Leaf", rect: {x: 0, y: 0, width: 50, height: 30}});
	bridge.sync();
	const leafBtn = h.buttonsByLabel().get("Leaf");
	pointerDown(stage, 325, 215);
	snap = bridge.snapshot();
	assert.equal(snap.intent, leaf);
	assert.equal(snap.activeOwner, leaf);
	assert.equal(document.activeElement, leafBtn);
});

test("Enter and Space on a proxy prevent native activation and dispatch exactly one bubbling click with stage center and native event", () => {
	const h = harness();
	const {c, document, stage, bridge} = h;

	const k1 = new c.Shape(); k1.x = 100; k1.y = 120;
	k1.graphics.beginFill("#f00").drawRect(0, 0, 40, 20);
	const k2 = new c.Shape(); k2.x = 200; k2.y = 120;
	k2.graphics.beginFill("#0f0").drawRect(0, 0, 40, 20);
	stage.addChild(k1, k2);
	bridge.register(k1, {label: "KeyOne", rect: {x: 0, y: 0, width: 40, height: 20}});
	bridge.register(k2, {label: "KeyTwo", rect: {x: 0, y: 0, width: 40, height: 20}});
	bridge.sync();

	const k1Clicks = [];
	const k2Clicks = [];
	const stageClicks = [];
	const k1Downs = [];
	const k1Pressups = [];
	k1.addEventListener("click", e => k1Clicks.push(e));
	k2.addEventListener("click", e => k2Clicks.push(e));
	stage.addEventListener("click", e => stageClicks.push(e.target));
	k1.addEventListener("mousedown", e => k1Downs.push(e));
	k1.addEventListener("pressup", e => k1Pressups.push(e));

	assert.equal(bridge.focus(k1), true);
	assert.equal(document.activeElement.getAttribute("aria-label"), "KeyOne");

	const enterEvt = dispatchKey(document.activeElement, "Enter");
	assert.equal(enterEvt.defaultPrevented, true);
	assert.equal(k1Clicks.length, 1);
	assert.equal(k1Clicks[0].target, k1);
	assert.equal(k1Clicks[0].bubbles, true);
	assert.equal(k1Clicks[0].stageX, 120); // rect center (20,10) + object (100,120)
	assert.equal(k1Clicks[0].stageY, 130);
	assert.equal(k1Clicks[0].nativeEvent, enterEvt);
	assert.equal(k1Downs.length, 0); // no synthesized pointer sequence
	assert.equal(k1Pressups.length, 0);

	// A non-activation key does nothing.
	dispatchKey(document.activeElement, "Tab");
	dispatchKey(document.activeElement, "a");
	assert.equal(k1Clicks.length, 1);

	// Direct activate() passes nativeEvent=null and returns true.
	assert.equal(bridge.activate(), true);
	assert.equal(k1Clicks.length, 2);
	assert.equal(k1Clicks[1].nativeEvent, null);
	const fakeNative = {kind: "synthetic"};
	assert.equal(bridge.activate(fakeNative), true);
	assert.equal(k1Clicks.length, 3);
	assert.equal(k1Clicks[2].nativeEvent, fakeNative);
	assert.equal(stageClicks.filter(t => t === k1).length, 3);

	// Space on the second proxy uses its own center and native event.
	assert.equal(bridge.focus(k2), true);
	const spaceEvt = dispatchKey(document.activeElement, " ");
	assert.equal(spaceEvt.defaultPrevented, true);
	assert.equal(k2Clicks.length, 1);
	assert.equal(k2Clicks[0].target, k2);
	assert.equal(k2Clicks[0].stageX, 220);
	assert.equal(k2Clicks[0].stageY, 130);
	assert.equal(k2Clicks[0].nativeEvent, spaceEvt);
	assert.equal(stageClicks.filter(t => t === k2).length, 1);
});

test("real DOM focus on a proxy rewrites intent to that proxy's owner", () => {
	const h = harness();
	const {document, stage, host, bridge} = h;
	const t1 = new h.c.Shape(); t1.x = 10; t1.y = 10;
	const t2 = new h.c.Shape(); t2.x = 100; t2.y = 10;
	stage.addChild(t1, t2);
	bridge.register(t1, {label: "TabOne", rect: {x: 0, y: 0, width: 40, height: 40}});
	bridge.register(t2, {label: "TabTwo", rect: {x: 0, y: 0, width: 40, height: 40}});
	bridge.sync();

	const [b1, b2] = host.children;
	assert.equal(document.activeElement, document.body);

	// The mock Element.focus() runs the real DOM focus/blur event path; a
	// browser Tab produces the same focus event on the newly focused button.
	b1.focus();
	assert.equal(document.activeElement, b1);
	assert.equal(bridge.snapshot().intent, t1);
	assert.equal(bridge.snapshot().activeOwner, t1);

	b2.focus();
	assert.equal(document.activeElement, b2);
	assert.equal(bridge.snapshot().intent, t2);
	assert.equal(bridge.snapshot().activeOwner, t2);

	// A plain focus event dispatched on the node is the same intent source.
	b1.dispatchEvent({type: "focus"});
	assert.equal(bridge.snapshot().intent, t1);
});

test("focus() rejects unknown/invalid objects and the canvas is the empty fallback", () => {
	const h = harness();
	const {document, canvas, stage, host, bridge} = h;
	const lonely = new h.c.Shape(); lonely.x = 10; lonely.y = 10;
	stage.addChild(lonely);
	bridge.register(lonely, {label: "Lonely", rect: {x: 0, y: 0, width: 20, height: 20}});
	bridge.sync();

	assert.equal(bridge.focus(null), false);
	assert.equal(bridge.focus({}), false);
	assert.equal(bridge.focus(stage), false);

	stage.removeChild(lonely);
	assert.equal(bridge.focus(lonely), false);
	const snap = bridge.snapshot();
	assert.equal(snap.records.length, 0);
	assert.equal(snap.intent, null);
	assert.equal(snap.activeOwner, null);
	assert.equal(document.activeElement, canvas);
	assert.equal(canvas.getAttribute("tabindex"), "0");
	assert.equal(host.children.length, 0);

	// A later sync with no intent established does not proactively steal
	// focus back to a reappearing owner.
	stage.addChild(lonely);
	bridge.sync();
	assert.equal(bridge.snapshot().records.length, 1);
	assert.equal(document.activeElement, canvas);

	// An explicit focus works again and reuses the proxy node.
	assert.equal(bridge.focus(lonely), true);
	assert.equal(document.activeElement, host.children[0]);
});

test("focus callbacks that re-parent or unregister are re-confirmed against the latest tree", () => {
	const h = harness();
	const {document, stage, host, bridge} = h;

	// 9a: a focus listener re-parents the focused child into a merged group.
	const group = new h.c.Container();
	group.x = 0; group.y = 0; group.mouseChildren = false;
	stage.addChild(group);
	const child = new h.c.Shape(); child.x = 10; child.y = 10;
	child.graphics.beginFill("#f00").drawRect(0, 0, 20, 20);
	stage.addChild(child); // starts directly on the stage
	bridge.register(child, {label: "Child", rect: {x: 0, y: 0, width: 20, height: 20}});
	bridge.register(group, {label: "Group", rect: {x: 0, y: 0, width: 200, height: 100}});
	bridge.sync();

	const childBtn = h.buttonsByLabel().get("Child");
	const groupBtn = h.buttonsByLabel().get("Group");
	childBtn.addEventListener("focus", () => {
		group.addChild(child); // re-hang during the focus callback
	});

	const ok = bridge.focus(child);
	assert.equal(ok, true);
	let snap = bridge.snapshot();
	assert.equal(snap.records.length, 1);
	assert.equal(snap.records[0].owner, group);
	assertMembers(snap.records[0], [child, group]);
	assert.equal(snap.intent, child); // atomic intent survives the merge
	assert.equal(snap.activeOwner, group);
	assert.equal(document.activeElement, groupBtn);
	assert.equal(childBtn.parentNode, null);

	// Expanding restores the child's own (same) proxy and focus.
	group.mouseChildren = true;
	bridge.sync();
	assert.equal(bridge.snapshot().intent, child);
	assert.equal(document.activeElement, childBtn);
	assert.equal(host.children[0], childBtn);

	// 9b: a focus listener unregisters the focused owner; repair moves on.
	const o1 = new h.c.Shape(); o1.x = 400; o1.y = 10;
	const o2 = new h.c.Shape(); o2.x = 400; o2.y = 80;
	stage.addChild(o1, o2);
	bridge.register(o1, {label: "Gone", rect: {x: 0, y: 0, width: 30, height: 30}});
	bridge.register(o2, {label: "Next", rect: {x: 0, y: 0, width: 30, height: 30}});
	bridge.sync();
	const goneBtn = h.buttonsByLabel().get("Gone");
	const nextBtn = h.buttonsByLabel().get("Next");
	goneBtn.addEventListener("focus", () => { bridge.unregister(o1); });

	const focusOk = bridge.focus(o1);
	assert.equal(focusOk, false); // requested target was unregistered
	snap = bridge.snapshot();
	assertOwners(snap.records, [child, group, o2]); // the earlier harness owners remain
	assert.equal(snap.records.some(r => r.owner === o1), false);
	assert.equal(snap.intent, o2);
	assert.equal(snap.activeOwner, o2);
	assert.equal(document.activeElement, nextBtn);
	assert.equal(goneBtn.parentNode, null);
	assert.equal(host.children.length, 3);
	assert.equal(host.children[2], nextBtn);
});

test("reentrant sync only schedules coordination and listeners are installed once", () => {
	const h = harness();
	const {document, stage, host, bridge} = h;
	const o1 = new h.c.Shape(); o1.x = 10; o1.y = 10;
	const o2 = new h.c.Shape(); o2.x = 80; o2.y = 10;
	stage.addChild(o1, o2);
	bridge.register(o1, {label: "R1", rect: {x: 0, y: 0, width: 40, height: 40}});
	bridge.register(o2, {label: "R2", rect: {x: 0, y: 0, width: 40, height: 40}});
	bridge.sync();

	assert.equal(stage._listeners.mousedown.length, 1);
	for (let i = 0; i < 10; i++) { bridge.sync(); }
	assert.equal(stage._listeners.mousedown.length, 1);

	const b1 = host.children[0];
	assert.equal(b1.listeners.get("keydown").size, 1);
	assert.equal(b1.listeners.get("focus").size, 1);
	for (let i = 0; i < 10; i++) { bridge.sync(); }
	assert.equal(b1.listeners.get("keydown").size, 1);
	assert.equal(b1.listeners.get("focus").size, 1);

	// A sync triggered from inside a focus callback is coalesced and converges
	// without re-firing the focus callback.
	let focusCalls = 0;
	b1.addEventListener("focus", () => {
		focusCalls++;
		if (focusCalls === 1) { bridge.sync(); }
	});
	assert.equal(bridge.focus(o1), true);
	assert.equal(focusCalls, 1);
	assert.equal(document.activeElement, b1);
	assert.equal(bridge.snapshot().intent, o1);

	// A sync triggered from inside a click callback must not duplicate click.
	let clicks = 0;
	o1.addEventListener("click", () => {
		clicks++;
		bridge.sync();
		bridge.sync();
	});
	dispatchKey(b1, "Enter");
	assert.equal(clicks, 1);
	bridge.sync();
	assert.equal(clicks, 1);
});

test("a click callback that deletes the owner triggers ordered focus repair after dispatch", () => {
	// Three owners: keyboard activation of the middle one deletes it; the
	// ring search from the old activeOwner lands on the next valid owner.
	{
		const h = harness();
		const {document, stage, host, bridge} = h;
		const owners = [];
		const clicks = [];
		for (let i = 0; i < 3; i++) {
			const o = new h.c.Shape();
			o.x = 10 + i * 70; o.y = 10;
			o.graphics.beginFill(["#f00", "#0f0", "#00f"][i]).drawRect(0, 0, 40, 40);
			stage.addChild(o);
			bridge.register(o, {label: `Owner${i + 1}`, rect: {x: 0, y: 0, width: 40, height: 40}});
			o.addEventListener("click", () => {
				clicks.push(o);
				if (i === 1) {
					stage.removeChild(o);
					bridge.unregister(o);
				}
			});
			owners.push(o);
		}
		bridge.sync();
		assert.equal(bridge.focus(owners[1]), true);
		const keyEvt = dispatchKey(document.activeElement, "Enter");
		assert.equal(keyEvt.defaultPrevented, true);
		assert.equal(clicks.length, 1);
		assert.equal(clicks[0], owners[1]);

		const snap = bridge.snapshot();
		assertOwners(snap.records, [owners[0], owners[2]]);
		assert.equal(snap.intent, owners[2]);
		assert.equal(snap.activeOwner, owners[2]);
		const nextBtn = h.buttonsByLabel().get("Owner3");
		assert.equal(document.activeElement, nextBtn);
		assert.equal(host.children.length, 2);
	}

	// The only owner deleting itself leaves no candidate: both identities
	// clear and focus moves to the tabindex=0 canvas.
	{
		const h = harness();
		const {document, canvas, stage, bridge} = h;
		const solo = new h.c.Shape(); solo.x = 10; solo.y = 10;
		stage.addChild(solo);
		bridge.register(solo, {label: "Solo", rect: {x: 0, y: 0, width: 40, height: 40}});
		let clicked = 0;
		solo.addEventListener("click", () => {
			clicked++;
			stage.removeChild(solo);
			bridge.unregister(solo);
		});
		bridge.sync();
		assert.equal(bridge.focus(solo), true);
		assert.equal(bridge.activate(), true);
		assert.equal(clicked, 1);
		const snap = bridge.snapshot();
		assert.equal(snap.records.length, 0);
		assert.equal(snap.intent, null);
		assert.equal(snap.activeOwner, null);
		assert.equal(document.activeElement, canvas);
		assert.equal(h.host.children.length, 0);
	}
});

test("dispose removes created proxies and listeners and leaves the bridge inert", () => {
	const h = harness();
	const {document, stage, host, bridge} = h;
	const o1 = new h.c.Shape(); o1.x = 10; o1.y = 10;
	const o2 = new h.c.Shape(); o2.x = 80; o2.y = 10;
	stage.addChild(o1, o2);
	bridge.register(o1, {label: "D1", rect: {x: 0, y: 0, width: 30, height: 30}});
	bridge.register(o2, {label: "D2", rect: {x: 0, y: 0, width: 30, height: 30}});
	bridge.sync();
	const [b1, b2] = host.children;

	const spy = () => {};
	stage.addEventListener("mousedown", spy);
	assert.equal(stage._listeners.mousedown.length, 2);

	bridge.dispose();
	assert.equal(host.children.length, 0);
	assert.equal(b1.parentNode, null);
	assert.equal(b2.parentNode, null);
	assert.equal(stage._listeners.mousedown.length, 1);
	assert.equal(stage._listeners.mousedown[0], spy); // bridge handler removed
	assert.equal(b1.listeners.get("keydown").size, 0);
	assert.equal(b1.listeners.get("focus").size, 0);

	// Idempotent and inert afterwards.
	assert.doesNotThrow(() => bridge.dispose());
	assert.doesNotThrow(() => bridge.sync());
	assert.equal(bridge.activate(), false);
	assert.equal(bridge.focus(o1), false);
	assert.equal(bridge.snapshot().records.length, 0);
	assert.equal(host.children.length, 0);

	// The untouched Stage interaction path still dispatches to the test spy.
	const data = stage._getPointerData(-1);
	Object.assign(data, {x: 20, y: 20, rawX: 20, rawY: 20, inBounds: true});
	assert.doesNotThrow(() => stage._handlePointerDown(-1, {preventDefault() {}}, null, null));
});

test("activate re-confirms after focus callbacks: lost target repairs only; explicit redirect clicks the new owner", () => {
	// Block A: the pre-activation focus sync fires a focus callback that
	// unregisters the original owner without redirecting. activate must repair
	// focus (ring search to the next owner), return false and click nothing.
	{
		const h = harness();
		const {document, stage, host, bridge} = h;
		const o1 = new h.c.Shape(); o1.x = 10; o1.y = 10;
		const o2 = new h.c.Shape(); o2.x = 120; o2.y = 10;
		stage.addChild(o1, o2);
		bridge.register(o1, {label: "ActA", rect: {x: 0, y: 0, width: 40, height: 40}});
		bridge.register(o2, {label: "ActB", rect: {x: 0, y: 0, width: 40, height: 40}});
		bridge.sync();
		const aBtn = host.children[0];
		const bBtn = host.children[1];
		const clicks = [];
		o1.addEventListener("click", () => clicks.push(o1));
		o2.addEventListener("click", () => clicks.push(o2));

		assert.equal(bridge.focus(o1), true);
		// Arm the mutation for the NEXT focus event (the one activate triggers
		// after we detach DOM activeElement to the body).
		aBtn.addEventListener("focus", () => { bridge.unregister(o1); });
		document.activeElement = document.body;

		const keyEvt = {type: "keydown", key: "Enter"};
		const result = bridge.activate(keyEvt, o1);
		assert.equal(result, false);
		assert.deepEqual(clicks, []);
		const snap = bridge.snapshot();
		assertOwners(snap.records, [o2]);
		assert.equal(snap.intent, o2);
		assert.equal(snap.activeOwner, o2);
		assert.equal(document.activeElement, bBtn);
		assert.equal(aBtn.parentNode, null);
	}

	// Block B: the focus callback explicitly focuses another valid object;
	// activate follows the latest intent and dispatches the click on it.
	{
		const h = harness();
		const {document, stage, host, bridge} = h;
		const o1 = new h.c.Shape(); o1.x = 10; o1.y = 10;
		const o2 = new h.c.Shape(); o2.x = 120; o2.y = 10;
		stage.addChild(o1, o2);
		bridge.register(o1, {label: "RedirA", rect: {x: 0, y: 0, width: 40, height: 40}});
		bridge.register(o2, {label: "RedirB", rect: {x: 0, y: 0, width: 40, height: 40}});
		bridge.sync();
		const aBtn = host.children[0];
		const bBtn = host.children[1];
		const clicks = [];
		o1.addEventListener("click", () => clicks.push(o1));
		o2.addEventListener("click", e => clicks.push(e.target));

		assert.equal(bridge.focus(o1), true);
		aBtn.addEventListener("focus", () => { bridge.focus(o2); });
		document.activeElement = document.body;

		const keyEvt = {type: "keydown", key: "Enter"};
		const result = bridge.activate(keyEvt, o1);
		assert.equal(result, true);
		assert.equal(clicks.length, 1);
		assert.equal(clicks[0], o2);
		const snap = bridge.snapshot();
		assert.equal(snap.intent, o2);
		assert.equal(snap.activeOwner, o2);
		assert.equal(document.activeElement, bBtn);
	}
});

test("examples/focus-bridge.html exists, loads the sources and FocusBridge, and has valid inline script", () => {
	const htmlPath = path.resolve(__dirname, "..", "examples", "focus-bridge.html");
	assert.ok(fs.existsSync(htmlPath), "examples/focus-bridge.html must exist");
	const html = fs.readFileSync(htmlPath, "utf8");
	for (const needle of [
		"src/easeljs/ui/FocusBridge.js",
		"src/easeljs/display/Stage.js",
		"src/easeljs/display/Container.js",
		"src/createjs/events/EventDispatcher.js",
		'id="focus-host"',
		"FocusBridge",
		"Tab",
		"Enter"
	]) {
		assert.ok(html.includes(needle), `example HTML must contain ${needle}`);
	}

	// Compile (do not run) every inline script block to catch syntax errors.
	const inlineRe = /<script(?![^>]*\bsrc=)[^>]*>([\s\S]*?)<\/script>/gi;
	let match;
	let blocks = 0;
	while ((match = inlineRe.exec(html)) !== null) {
		blocks++;
		new vm.Script(match[1], {filename: `examples/focus-bridge.html#inline-${blocks}`});
	}
	assert.ok(blocks >= 1, "example must contain an inline application script");
});

// --- small geometry helpers for CSS matrix assertions ---
function parseMatrix(transform) {
	const m = /matrix\(([^)]+)\)/.exec(transform || "");
	if (!m) { return null; }
	return m[1].split(",").map(s => Number(s.trim()));
}
function cssBoxCorners(m, w, h) {
	// CSS matrix(a,b,c,d,e,f) with transform-origin:0 0 maps the border box
	// corners (0,0),(w,0),(w,h),(0,h) as x'=a*x+c*y+e, y'=b*x+d*y+f.
	const pts = [[0, 0], [w, 0], [w, h], [0, h]];
	return pts.map(([x, y]) => ({
		x: m[0] * x + m[2] * y + m[4],
		y: m[1] * x + m[3] * y + m[5]
	}));
}
