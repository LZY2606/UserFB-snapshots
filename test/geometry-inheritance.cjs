"use strict";

// Geometry inheritance checks driven through the production model loader and the native CHistory.
const c = require("../task_support/model.cjs");
const { AscCommonSlide: S, AscFormat: f, AscCommon: C, AscDFH: D } = c;
const H = C.History;

const geometry = s => [s.x, s.y, s.extX, s.extY, s.rot, s.flipH, s.flipV];

// Objects produced inside the model VM have a different Object.prototype, so
// strict deepEqual only works for arrays/primitives. Compare plain objects by shape.
function same(check, actual, expected) {
	check.equal(JSON.stringify(actual), JSON.stringify(expected));
}

// Build a master/layout/slide chain. Pages created here carry no history of their own.
function buildChain() {
	const master = c.makePage(S.MasterSlide);
	const layout = c.makePage(S.SlideLayout);
	const slide = c.makePage(S.Slide);
	layout.Master = master;
	slide.Layout = layout;
	return { master, layout, slide };
}

// Write rot/flip onto a layout/master placeholder (units: radians).
function setRotFlip(shape, rot, flipH, flipV) {
	const x = shape.spPr.xfrm;
	x.rot = rot;
	x.flipH = flipH;
	x.flipV = flipV;
}

function resetHistory() {
	H.Clear();
	H.TurnOn();
}

// ---------------------------------------------------------------------------
// groups: the four geometry groups, enable semantics, validation, immutability
// ---------------------------------------------------------------------------
async function groups({ check }) {
	resetHistory();
	const chain = buildChain();
	const { master, layout, slide } = chain;
	c.makeShape(master, 1, [1, 2, 50, 25]);
	c.makeShape(layout, 1, [10, 20, 100, 50]);
	const rotatedLayout = c.makeShape(layout, 2, [12, 22, 40, 30]);
	setRotFlip(rotatedLayout, 0.6, true, false);

	// Placeholder without a local xfrm: every group is inherited after enable.
	const inherited = c.makeShape(slide, 1, null);
	// Placeholder with a complete local xfrm, partly equal to the parent values.
	const local = c.makeShape(slide, 2, [12, 22, 40, 30]);
	setRotFlip(local, 0.6, true, false);
	// A regular, never-enabled placeholder stays on the legacy code path.
	const control = c.makeShape(slide, 1, null);

	H.Create_NewPoint(1);
	inherited.enableGeometryInheritance();
	inherited.recalculateTransform();

	const info = inherited.getGeometryInheritance();
	check.equal(info.enabled, true);
	same(check, info.overrides, {});
	same(check, info.effective.position, { x: 10, y: 20 });
	same(check, info.effective.size, { width: 100, height: 50 });
	check.equal(info.effective.rotation, 0);
	same(check, info.effective.flip, { horizontal: false, vertical: false });
	check.equal(info.detached, false);
	check.deepEqual(geometry(inherited), [10, 20, 100, 50, 0, false, false]);
	// effective always exposes exactly the four groups.
	same(check, Object.keys(info.effective).sort(), ["flip", "position", "rotation", "size"]);

	// Repeated enable changes neither the document nor the history.
	const pointsBeforeRepeat = H.Points.length;
	const itemsBeforeRepeat = H.Points[H.Index].Items.length;
	inherited.enableGeometryInheritance();
	check.equal(H.Points.length, pointsBeforeRepeat);
	check.equal(H.Points[H.Index].Items.length, itemsBeforeRepeat);

	// A complete local xfrm at enable time makes all four groups explicit,
	// including values that happen to equal the parent and explicit 0 / false.
	local.enableGeometryInheritance();
	local.recalculateTransform();
	const localInfo = local.getGeometryInheritance();
	same(check, Object.keys(localInfo.overrides).sort(), ["flip", "position", "rotation", "size"]);
	same(check, localInfo.overrides.position, { x: 12, y: 22 });
	same(check, localInfo.overrides.size, { width: 40, height: 30 });
	check.equal(localInfo.overrides.rotation, 0.6);
	same(check, localInfo.overrides.flip, { horizontal: true, vertical: false });
	// Equality with the parent is not used to infer coverage: the flip stays explicit.
	local.clearGeometryOverride("flip");
	check.equal(Object.prototype.hasOwnProperty.call(local.getGeometryInheritance().overrides, "flip"), false);
	same(check, local.getGeometryInheritance().effective.flip, { horizontal: true, vertical: false });

	// Explicit zero is a real override, never an uncovered group.
	inherited.setGeometryOverride("position", { x: 0, y: 20 });
	inherited.recalculateTransform();
	same(check, inherited.getGeometryInheritance().effective.position, { x: 0, y: 20 });
	check.deepEqual(geometry(inherited), [0, 20, 100, 50, 0, false, false]);

	// Rotation / flip groups drive the same fields and the same matrix.
	const rotShape = c.makeShape(slide, 2, null);
	rotShape.enableGeometryInheritance();
	rotShape.setGeometryOverride("rotation", 0.5);
	rotShape.setGeometryOverride("flip", { horizontal: true, vertical: false });
	rotShape.recalculateTransform();
	check.equal(rotShape.rot, 0.5);
	check.equal(rotShape.flipH, true);
	check.equal(rotShape.flipV, false);
	const centerX = rotShape.x + rotShape.extX / 2;
	const centerY = rotShape.y + rotShape.extY / 2;
	// The local center is mapped onto the slide-space center.
	check.ok(Math.abs(rotShape.transform.TransformPointX(rotShape.extX / 2, rotShape.extY / 2) - centerX) < 1e-9);
	check.ok(Math.abs(rotShape.transform.TransformPointY(rotShape.extX / 2, rotShape.extY / 2) - centerY) < 1e-9);
	// The inverse matrix reverses the transform for any local point, flips included.
	const localX = 3, localY = 4;
	const slideX = rotShape.transform.TransformPointX(localX, localY);
	const slideY = rotShape.transform.TransformPointY(localX, localY);
	check.ok(Math.abs(rotShape.invertTransform.TransformPointX(slideX, slideY) - localX) < 1e-9);
	check.ok(Math.abs(rotShape.invertTransform.TransformPointY(slideX, slideY) - localY) < 1e-9);

	// Invalid calls throw and leave the document and history untouched.
	const fresh = c.makeShape(slide, 3, null);
	const itemsBeforeBad = H.Points[H.Index].Items.length;
	check.throws(() => fresh.setGeometryOverride("size", { width: 0, height: 5 }));
	check.throws(() => inherited.setGeometryOverride("size", { width: 10, height: -5 }));
	check.throws(() => inherited.setGeometryOverride("position", { x: NaN, y: 2 }));
	check.throws(() => inherited.setGeometryOverride("rotation", "0.5"));
	check.throws(() => inherited.setGeometryOverride("flip", { horizontal: 1, vertical: false }));
	check.throws(() => inherited.setGeometryOverride("unknown", {}));
	check.throws(() => inherited.clearGeometryOverride("unknown"));
	check.equal(fresh.geometryInheritance, undefined);
	check.equal(H.Points[H.Index].Items.length, itemsBeforeBad);

	// A same-identity, same-value write does not grow the history.
	const itemsBeforeNoop = H.Points[H.Index].Items.length;
	inherited.setGeometryOverride("position", { x: 0, y: 20 });
	check.equal(H.Points[H.Index].Items.length, itemsBeforeNoop);

	// The returned report is a detached copy: mutating it cannot touch the document.
	const report = inherited.getGeometryInheritance();
	report.enabled = false;
	report.overrides.position.x = 999;
	report.effective.size.width = 999;
	const again = inherited.getGeometryInheritance();
	check.equal(again.enabled, true);
	check.equal(again.overrides.position.x, 0);
	check.equal(again.effective.size.width, 100);

	// Regular placeholders and ordinary shapes keep their original behavior.
	check.equal(control.geometryInheritance, undefined);
	control.recalculateTransform();
	check.deepEqual(geometry(control), [10, 20, 100, 50, 0, false, false]);
}

// ---------------------------------------------------------------------------
// layout: changeLayout keeps overrides/identity, freezes when no source exists,
// then re-attaches; uncovered groups keep following parent changes.
// ---------------------------------------------------------------------------
async function layout({ check }) {
	resetHistory();
	const main = buildChain();
	const master1 = main.master, layout1 = main.layout, slide = main.slide;
	c.makeShape(master1, 1, [1, 2, 50, 25]);
	const layoutShape1 = c.makeShape(layout1, 1, [10, 20, 100, 50]);
	c.makeShape(layout1, 3, [5, 6, 8, 9]);

	// A second layout with matching placeholders but different geometry.
	const layout2 = c.makePage(S.SlideLayout);
	layout2.Master = master1;
	c.makeShape(layout2, 1, [30, 40, 130, 70]);
	c.makeShape(layout2, 2, [40, 50, 60, 30]);
	c.makeShape(layout2, 3, [50, 60, 80, 90]);

	// A chain without any matching valid transform.
	const master0 = c.makePage(S.MasterSlide);
	const layout0 = c.makePage(S.SlideLayout);
	layout0.Master = master0;

	const ph = c.makeShape(slide, 1, null);
	// Local-enabled placeholder whose whole xfrm is explicit.
	const localPh = c.makeShape(slide, 3, [5, 6, 8, 9]);
	// Legacy control placeholder with a complete local xfrm.
	const control = c.makeShape(slide, 2, [7, 8, 20, 10]);
	const contentMarker = {};
	ph.contentMarker = contentMarker;
	const localXfrmRef = localPh.spPr.xfrm;
	const phId = ph.Get_Id();

	H.Create_NewPoint(1);
	ph.enableGeometryInheritance();
	ph.setGeometryOverride("position", { x: 0, y: 20 });
	ph.recalculateTransform();
	localPh.enableGeometryInheritance();
	localPh.recalculateTransform();
	check.deepEqual(geometry(ph), [0, 20, 100, 50, 0, false, false]);

	// The required example: parent size changes, the overridden position does not.
	layoutShape1.spPr.xfrm.extX = 120;
	layoutShape1.spPr.xfrm.extY = 60;
	ph.recalculateTransform();
	check.deepEqual(geometry(ph), [0, 20, 120, 60, 0, false, false]);
	same(check, Object.keys(ph.getGeometryInheritance().overrides), ["position"]);

	// Switch to a layout with no matching transform: freeze the pre-switch effective geometry.
	H.Create_NewPoint(2);
	slide.changeLayout(layout0);
	ph.recalculateTransform();
	localPh.recalculateTransform();
	let info = ph.getGeometryInheritance();
	check.equal(slide.Layout, layout0);
	check.equal(info.detached, true);
	check.deepEqual(geometry(ph), [0, 20, 120, 60, 0, false, false]);
	// The freeze is only a temporary source: it never becomes an explicit override.
	same(check, Object.keys(info.overrides), ["position"]);
	// Object identity, id, spTree position and content survive the switch.
	check.equal(slide.cSld.spTree[0], ph);
	check.equal(ph.Get_Id(), phId);
	check.equal(ph.contentMarker, contentMarker);
	check.equal(localPh.spPr.xfrm, localXfrmRef);
	check.deepEqual(geometry(localPh), [5, 6, 8, 9, 0, false, false]);

	// While detached, local groups can still be modified and cleared.
	ph.setGeometryOverride("size", { width: 70, height: 35 });
	ph.recalculateTransform();
	check.deepEqual(geometry(ph), [0, 20, 70, 35, 0, false, false]);
	check.equal(ph.getGeometryInheritance().detached, true);
	ph.clearGeometryOverride("size");
	ph.recalculateTransform();
	check.deepEqual(geometry(ph), [0, 20, 120, 60, 0, false, false]);
	same(check, Object.keys(ph.getGeometryInheritance().overrides), ["position"]);

	// Switch back to a layout with a matching source: re-attach and follow it again.
	H.Create_NewPoint(3);
	slide.changeLayout(layout1);
	ph.recalculateTransform();
	info = ph.getGeometryInheritance();
	check.equal(info.detached, false);
	check.deepEqual(geometry(ph), [0, 20, 120, 60, 0, false, false]);
	same(check, Object.keys(info.overrides), ["position"]);

	// Another layout switch: uncovered groups immediately follow the new layout/master.
	H.Create_NewPoint(4);
	slide.changeLayout(layout2);
	ph.recalculateTransform();
	info = ph.getGeometryInheritance();
	check.equal(info.detached, false);
	check.deepEqual(geometry(ph), [0, 20, 130, 70, 0, false, false]);
	check.equal(ph.getHierarchy()[0], layout2.cSld.spTree[0]);
	check.equal(slide.cSld.spTree[0], ph);
	// Explicit local placeholder keeps all four overrides and its local xfrm object.
	localPh.recalculateTransform();
	same(check, Object.keys(localPh.getGeometryInheritance().overrides).sort(),
		["flip", "position", "rotation", "size"]);
	check.deepEqual(geometry(localPh), [5, 6, 8, 9, 0, false, false]);
	check.equal(localPh.spPr.xfrm, localXfrmRef);

	// A never-enabled placeholder keeps the legacy changeLayout behavior: its complete
	// local xfrm was cleared when the new layout provided a matching valid transform.
	check.equal(control.geometryInheritance, undefined);
	control.recalculateTransform();
	check.equal(control.spPr.xfrm, null);
	check.deepEqual(geometry(control), [40, 50, 60, 30, 0, false, false]);

	// First enable with neither a parent source nor a local xfrm: the built-in default
	// geometry is used as the frozen source, with no explicit overrides.
	const emptyMaster = c.makePage(S.MasterSlide);
	const emptyLayout = c.makePage(S.SlideLayout);
	const emptySlide = c.makePage(S.Slide);
	emptyLayout.Master = emptyMaster;
	emptySlide.Layout = emptyLayout;
	const defaultPh = c.makeShape(emptySlide, 7, null);
	H.Create_NewPoint(5);
	defaultPh.enableGeometryInheritance();
	defaultPh.recalculateTransform();
	let defaultInfo = defaultPh.getGeometryInheritance();
	check.equal(defaultInfo.detached, true);
	same(check, defaultInfo.overrides, {});
	same(check, defaultInfo.effective, {
		position: { x: 0, y: 0 },
		size: { width: 5, height: 5 },
		rotation: 0,
		flip: { horizontal: false, vertical: false }
	});
	// Re-connecting that slide to a layout with a matching source clears the detached flag.
	const linkedLayout = c.makePage(S.SlideLayout);
	linkedLayout.Master = emptyMaster;
	c.makeShape(linkedLayout, 7, [8, 9, 12, 14]);
	H.Create_NewPoint(6);
	emptySlide.changeLayout(linkedLayout);
	defaultPh.recalculateTransform();
	defaultInfo = defaultPh.getGeometryInheritance();
	check.equal(defaultInfo.detached, false);
	same(check, defaultInfo.overrides, {});
	check.deepEqual(geometry(defaultPh), [8, 9, 12, 14, 0, false, false]);
}

// ---------------------------------------------------------------------------
// history: native CHistory points, undo/redo of enable/override/clear/changeLayout
// ---------------------------------------------------------------------------
async function history({ check }) {
	resetHistory();
	const main = buildChain();
	const master1 = main.master, layout1 = main.layout, slide = main.slide;
	c.makeShape(master1, 1, [1, 2, 50, 25]);
	const layoutShape1 = c.makeShape(layout1, 1, [10, 20, 100, 50]);
	c.makeShape(layout1, 2, [9, 9, 11, 12]);

	const layout2 = c.makePage(S.SlideLayout);
	layout2.Master = master1;
	c.makeShape(layout2, 2, [40, 50, 60, 30]);

	const master0 = c.makePage(S.MasterSlide);
	const layout0 = c.makePage(S.SlideLayout);
	layout0.Master = master0;

	const ph = c.makeShape(slide, 1, null);
	const control = c.makeShape(slide, 2, [7, 8, 20, 10]);

	// First enable occupies exactly one history operation.
	H.Create_NewPoint(1);
	check.equal(H.Points[H.Index].Items.length, 0);
	ph.enableGeometryInheritance();
	ph.recalculateTransform();
	check.equal(H.Points[H.Index].Items.length, 1);
	check.equal(H.Points[H.Index].Items[0].Data.Type, D.historyitem_ShapeSetGeometryInheritance);

	// One override = one more operation; a no-op write adds nothing.
	H.Create_NewPoint(2);
	ph.setGeometryOverride("position", { x: 0, y: 20 });
	check.equal(H.Points[H.Index].Items.length, 1);
	const noopPoints = H.Points.length;
	ph.setGeometryOverride("position", { x: 0, y: 20 });
	check.equal(H.Points.length, noopPoints);

	H.Create_NewPoint(3);
	ph.setGeometryOverride("size", { width: 70, height: 35 });
	ph.recalculateTransform();
	check.deepEqual(geometry(ph), [0, 20, 70, 35, 0, false, false]);

	// Parent edits flow through recalculation without touching the override identity.
	layoutShape1.spPr.xfrm.extX = 120;
	layoutShape1.spPr.xfrm.extY = 60;
	ph.recalculateTransform();
	check.deepEqual(geometry(ph), [0, 20, 70, 35, 0, false, false]);

	// changeLayout is a single history point carrying both the layout change and
	// the geometry-state (freeze) transition.
	H.Create_NewPoint(4);
	const pointCountBeforeLayout = H.Points.length;
	slide.changeLayout(layout0);
	ph.recalculateTransform();
	check.equal(H.Points.length, pointCountBeforeLayout);
	const types = H.Points[H.Index].Items.map(item => item.Data.Type);
	check.ok(types.indexOf(D.historyitem_SlideSetLayout) >= 0);
	check.ok(types.indexOf(D.historyitem_ShapeSetGeometryInheritance) >= 0);
	check.equal(ph.getGeometryInheritance().detached, true);
	check.equal(ph.geometryInheritanceFindParentXfrm(), null);

	// Undo the layout switch: layout ownership, frozen source and geometry are restored.
	H.Undo();
	ph.recalculateTransform();
	let info = ph.getGeometryInheritance();
	check.equal(slide.Layout, layout1);
	check.equal(info.detached, false);
	same(check, Object.keys(info.overrides).sort(), ["position", "size"]);
	check.deepEqual(geometry(ph), [0, 20, 70, 35, 0, false, false]);

	// Redo must not leave any stale old-layout cache: the chain has no source again.
	H.Redo();
	ph.recalculateTransform();
	info = ph.getGeometryInheritance();
	check.equal(slide.Layout, layout0);
	check.equal(info.detached, true);
	check.equal(ph.geometryInheritanceFindParentXfrm(), null);
	check.deepEqual(geometry(ph), [0, 20, 70, 35, 0, false, false]);
	const hierarchy = ph.getHierarchy();
	for (let i = 0; i < hierarchy.length; ++i) {
		check.equal(hierarchy[i], null);
	}

	// Undo the layout switch again to leave that point, then unwind the overrides and the enable.
	H.Undo(); // leave the changeLayout point
	ph.recalculateTransform();
	info = ph.getGeometryInheritance();
	check.equal(slide.Layout, layout1);
	check.equal(info.detached, false);
	same(check, Object.keys(info.overrides).sort(), ["position", "size"]);

	H.Undo(); // size override removed
	ph.recalculateTransform();
	info = ph.getGeometryInheritance();
	same(check, Object.keys(info.overrides), ["position"]);
	check.deepEqual(geometry(ph), [0, 20, 120, 60, 0, false, false]);

	H.Undo(); // position override removed
	ph.recalculateTransform();
	info = ph.getGeometryInheritance();
	same(check, Object.keys(info.overrides), []);
	check.deepEqual(geometry(ph), [10, 20, 120, 60, 0, false, false]);

	H.Undo(); // enable rolled back
	ph.recalculateTransform();
	check.equal(ph.getGeometryInheritance().enabled, false);
	same(check, ph.getGeometryInheritance().overrides, {});
	check.deepEqual(geometry(ph), [10, 20, 120, 60, 0, false, false]);

	// Redo everything: the full state including the detached freeze comes back.
	H.Redo(); // enable
	H.Redo(); // position override
	H.Redo(); // size override
	H.Redo(); // detached layout switch
	ph.recalculateTransform();
	info = ph.getGeometryInheritance();
	check.equal(info.enabled, true);
	check.equal(slide.Layout, layout0);
	check.equal(info.detached, true);
	same(check, Object.keys(info.overrides).sort(), ["position", "size"]);
	check.deepEqual(geometry(ph), [0, 20, 70, 35, 0, false, false]);

	// Clearing an override is its own operation and is reversible through history.
	H.Create_NewPoint(5);
	ph.clearGeometryOverride("size");
	ph.recalculateTransform();
	same(check, Object.keys(ph.getGeometryInheritance().overrides), ["position"]);
	check.deepEqual(geometry(ph), [0, 20, 70, 35, 0, false, false]); // frozen source still 70/35
	H.Undo();
	ph.recalculateTransform();
	same(check, Object.keys(ph.getGeometryInheritance().overrides).sort(), ["position", "size"]);

	// Errors never reach the history.
	const itemsBeforeError = H.Points[H.Index].Items.length;
	check.throws(() => ph.setGeometryOverride("rotation", null));
	check.throws(() => ph.clearGeometryOverride("nope"));
	check.equal(H.Points[H.Index].Items.length, itemsBeforeError);

	// The legacy placeholder's changeLayout still undoes together with the layout point.
	H.Create_NewPoint(6);
	slide.changeLayout(layout2);
	control.recalculateTransform();
	check.equal(control.spPr.xfrm, null);
	check.deepEqual(geometry(control), [40, 50, 60, 30, 0, false, false]);
	H.Undo();
	control.recalculateTransform();
	check.equal(slide.Layout, layout0);
	check.notEqual(control.spPr.xfrm, null);
	check.deepEqual(geometry(control), [7, 8, 20, 10, 0, false, false]);
}

module.exports = { groups, layout, history };
