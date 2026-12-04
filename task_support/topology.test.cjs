/**
 * topology.test.cjs — shared-edge chain editing for L.EditToolbar.Edit.
 *
 * Loaded by task_support/run-target.cjs as an async function receiving the
 * {group, check, equal, deepEqual} API. All scenarios drive the REAL
 * production marker/toolbar events through task_support/host.cjs (Leaflet
 * 1.9.4 + LinkeDOM); no edit handlers are stubbed.
 *
 * Groups (must run in this order): chains, validity, history, lifecycle.
 */
const fs = require('node:fs');
const path = require('node:path');
const {L, makeMap} = require('./host.cjs');

/* ------------------------------------------------------------------ */
/* Fixtures and helpers                                                */
/* ------------------------------------------------------------------ */

// Two parcels sharing one edge chain:
//   A ring order (lat,lng): A0(0,0) A1(0,10) A2(10,10) A3(10,0)
//   shared chain A vertices [1,2] = (0,10) -> (10,10)
//   B ring: B0(0,10) B1(0,20) B2(10,20) B3(10,10)
//   same polyline in reverse cyclic order: B vertices [3,0] = (10,10)->(0,10)
function fixtures() {
	const A = L.polygon([[0, 0], [0, 10], [10, 10], [10, 0]]);
	const B = L.polygon([[0, 10], [0, 20], [10, 20], [10, 10]]);
	// Same coordinates as B but never referenced by topology.
	const U = L.polygon([[0, 10], [0, 20], [10, 20], [10, 10]]);
	// Holed face sharing A's top edge A[2,3] = (10,10)->(10,0);
	// H[0,1] = (10,0)->(10,10) is the reversed chain.
	const H = L.polygon([
		[[10, 0], [10, 10], [20, 10], [20, 0]],
		[[12, 2], [12, 8], [18, 8], [18, 2]]
	]);
	return {A, B, U, H};
}

const G_AB = (A, B) => [
	{layer: A, ring: 0, vertices: [1, 2]},
	{layer: B, ring: 0, vertices: [3, 0]}
];
const G_AH = (A, H) => [
	{layer: A, ring: 0, vertices: [2, 3]},
	{layer: H, ring: 0, vertices: [0, 1]}
];

function coords(layer) {
	return layer.getLatLngs().map(function (ring) {
		return ring.map(function (p) { return [p.lat, p.lng]; });
	});
}
function ringCoords(layer, ring) {
	return layer.getLatLngs()[ring].map(function (p) { return [p.lat, p.lng]; });
}

function expectThrow(fn) {
	try {
		fn();
		return null;
	} catch (e) {
		return e;
	}
}

/* ------------------------------------------------------------------ */
/* Test module                                                         */
/* ------------------------------------------------------------------ */

module.exports = async function run(api) {
	const group = api.group;
	const check = api.check;
	const equal = api.equal;
	const deepEqual = api.deepEqual;

	/* ============================ chains ============================ */

	await group('chains', async function () {
		check(typeof L.EditToolbar.Edit === 'function', 'EditToolbar.Edit exists');
		check(typeof L.Topology.Model === 'function', 'Topology model exists');
		check(typeof L.Topology.Geom.validateLayer === 'function', 'geometry validator exists');

		// Basic build: reversed + wrap-around chain is accepted and modeled.
		{
			const map = makeMap();
			const fx = fixtures();
			const g = L.featureGroup([fx.A, fx.B, fx.U]).addTo(map);
			const topology = [G_AB(fx.A, fx.B)];
			const edit = new L.EditToolbar.Edit(map, {featureGroup: g, topology, selectedPathOptions: {maintainColor: true}});
			edit.enable();

			equal(edit._topoSession.model.chains.length, 2, 'two chain members modeled');
			equal(edit._topoSession.model.groups.length, 1, 'one group modeled');
			const cA = edit._topoSession.model.chains[0];
			const cB = edit._topoSession.model.chains[1];
			equal(cA.layer, fx.A, 'chain A layer identity');
			equal(cB.layer, fx.B, 'chain B layer identity');
			equal(cA.orient, 1, 'first member is canonical orientation');
			equal(cB.orient, -1, 'reversed member orientation recorded');
			deepEqual(cB.seq, [3, 0], 'wrap-around spec indices preserved as seq');
			equal(cB.dir, 1, 'wrap [3,0] follows increasing cyclic ring order');
			check(fx.A.editing._verticesHandlers.length === 1, 'simple polygon has one ring handler');
			edit.disable();
			map.remove();
		}

		// Configuration rejection table: every bad config throws at enable
		// time and leaves handler/toolbar/session state clean.
		{
			const map = makeMap();
			const fx = fixtures();
			const g = L.featureGroup([fx.A, fx.B]).addTo(map);
			const outsider = L.polygon([[100, 100], [101, 100], [101, 101]]);
			let startEvents = 0;
			map.on(L.Draw.Event.EDITSTART, function () { startEvents++; });

			const cases = [
				['empty group', [[]], /at least two/],
				['single member', [[{layer: fx.A, ring: 0, vertices: [1, 2]}]], /at least two/],
				['vertex out of range', [[{layer: fx.A, ring: 0, vertices: [1, 9]}, {layer: fx.B, ring: 0, vertices: [3, 0]}]], /out of range/],
				['negative index', [[{layer: fx.A, ring: 0, vertices: [-1, 2]}, {layer: fx.B, ring: 0, vertices: [3, 0]}]], /out of range/],
				['chain shorter than two', [[{layer: fx.A, ring: 0, vertices: [1]}, {layer: fx.B, ring: 0, vertices: [3, 0]}]], /at least two indices/],
				['duplicate vertices in chain', [[{layer: fx.A, ring: 0, vertices: [1, 1]}, {layer: fx.B, ring: 0, vertices: [3, 0]}]], /duplicate vertex/],
				['non-contiguous indices', [[{layer: fx.A, ring: 0, vertices: [1, 3]}, {layer: fx.B, ring: 0, vertices: [3, 0]}]], /contiguous/],
				['inconsistent direction', [[{layer: fx.A, ring: 0, vertices: [0, 2, 1]}, {layer: fx.B, ring: 0, vertices: [3, 0]}]], /contiguous/],
				['mismatched polylines', [[{layer: fx.A, ring: 0, vertices: [0, 1]}, {layer: fx.B, ring: 0, vertices: [0, 1]}]], /do not match/],
				['member vertex count mismatch', [[{layer: fx.A, ring: 0, vertices: [1, 2]}, {layer: fx.B, ring: 0, vertices: [3, 0, 1]}]], /vertex count/],
				['layer outside featureGroup', [[{layer: fx.A, ring: 0, vertices: [1, 2]}, {layer: outsider, ring: 0, vertices: [0, 1]}]], /not part of the featureGroup/],
				['missing ring', [[{layer: fx.A, ring: 5, vertices: [1, 2]}, {layer: fx.B, ring: 0, vertices: [3, 0]}]], /does not exist/],
				['hole ring on simple polygon', [[{layer: fx.A, ring: 1, vertices: [0, 1]}, {layer: fx.B, ring: 0, vertices: [3, 0]}]], /does not exist/],
				['duplicate member descriptor', [[{layer: fx.A, ring: 0, vertices: [1, 2]}, {layer: fx.A, ring: 0, vertices: [1, 2]}]], /duplicate chain member/]
			];

			for (const [name, topology, pattern] of cases) {
				const edit = new L.EditToolbar.Edit(map, {featureGroup: g, topology: topology});
				let enabledFired = false;
				edit.on('enabled', function () { enabledFired = true; });
				const err = expectThrow(function () { edit.enable(); });
				check(err !== null, 'reject config: ' + name);
				check(pattern.test(err && err.message || ''), 'reject reason for ' + name + ': ' + (err && err.message));
				equal(edit.enabled(), false, 'handler not enabled after bad config: ' + name);
				equal(edit._topoSession, null, 'no session left after bad config: ' + name);
				equal(enabledFired, false, 'enabled event not fired for bad config: ' + name);
				equal(fx.A.editing.enabled(), false, 'layer handles not enabled after bad config: ' + name);
			}
			equal(startEvents, 0, 'no EDITSTART while validating bad configs');

			// A valid configuration still enables after the failed attempts.
			const good = new L.EditToolbar.Edit(map, {
				featureGroup: g, topology: [G_AB(fx.A, fx.B)], selectedPathOptions: {maintainColor: true}
			});
			good.enable();
			equal(good.enabled(), true, 'valid config enables after rejections');
			equal(fx.A.editing._verticesHandlers[0]._markers.length, 4, 'handles created after recovery');
			good.disable();
			map.remove();
		}

		// Same coordinates do NOT imply association: the unbound duplicate U
		// stays untouched while the explicit A-B chain is dragged.
		{
			const map = makeMap();
			const fx = fixtures();
			const U = fx.U;
			const g = L.featureGroup([fx.A, fx.B, U]).addTo(map);
			const edit = new L.EditToolbar.Edit(map, {
				featureGroup: g, topology: [G_AB(fx.A, fx.B)], selectedPathOptions: {maintainColor: true}
			});
			let events = 0;
			map.on(L.Draw.Event.EDITVERTEX, function () { events++; });
			edit.enable();

			const hA = fx.A.editing._verticesHandlers[0];
			const mA1 = hA._markers[1]; // A1 = [0,10], chain pos 0
			mA1.fire('dragstart');
			mA1.setLatLng([2, 11]);
			mA1.fire('drag');
			mA1.fire('dragend');

			deepEqual(ringCoords(fx.A, 0)[1], [2, 11], 'A chain vertex moved');
			deepEqual(ringCoords(fx.B, 0)[0], [2, 11], 'reversed B counterpart moved (B ring idx0)');
			deepEqual(coords(U), [[[0, 10], [0, 20], [10, 20], [10, 10]]],
				'same-coordinate unbound layer U is not linked');
			equal(events, 1, 'one completion event for the coordinated drag');
			equal(fx.A.edited, true, 'A marked edited');
			equal(fx.B.edited, true, 'B marked edited');
			equal(U.edited, undefined, 'U not marked edited');

			// U remains independently editable through its own handles.
			const hU = U.editing._verticesHandlers[0];
			equal(hU._markers.length, 4, 'unbound layer keeps its own handles');
			const mU0 = hU._markers[0];
			mU0.fire('dragstart');
			mU0.setLatLng([-3, -4]);
			mU0.fire('drag');
			mU0.fire('dragend');
			deepEqual(ringCoords(U, 0)[0], [-3, -4], 'unbound U edits normally');
			deepEqual(ringCoords(fx.B, 0)[0], [2, 11], 'B unaffected by U edit');
			equal(events, 2, 'plain U edit publishes its own completion event');

			edit.disable();
			map.remove();
		}

		// One vertex belonging to two groups propagates transitively to all
		// associated members (A idx2 is in G1 and G2).
		{
			const map = makeMap();
			const fx = fixtures();
			const g = L.featureGroup([fx.A, fx.B, fx.H]).addTo(map);
			const topology = [G_AB(fx.A, fx.B), G_AH(fx.A, fx.H)];
			const edit = new L.EditToolbar.Edit(map, {
				featureGroup: g, topology: topology, selectedPathOptions: {maintainColor: true}
			});
			let events = 0;
			map.on(L.Draw.Event.EDITVERTEX, function () { events++; });
			edit.enable();

			const mShared = fx.A.editing._verticesHandlers[0]._markers[2]; // A2 = [10,10]
			mShared.fire('dragstart');
			mShared.setLatLng([12, 12]);
			mShared.fire('drag');
			mShared.fire('dragend');

			deepEqual(ringCoords(fx.A, 0)[2], [12, 12], 'shared A vertex moved');
			deepEqual(ringCoords(fx.B, 0)[3], [12, 12], 'G1 member B follows at reversed endpoint');
			deepEqual(ringCoords(fx.H, 0)[1], [12, 12], 'G2 holed member H outer follows');
			deepEqual(ringCoords(fx.H, 1), [[12, 2], [12, 8], [18, 8], [18, 2]], 'H hole untouched by outer chain drag');
			equal(events, 1, 'transitive gesture emits exactly one completion event');
			equal(edit._topoSession.lastError, null, 'transitive candidate is valid');

			edit.disable();
			map.remove();
		}

		// Chains may live on hole rings (ring >= 1) and every ring gets handles.
		{
			const map = makeMap();
			const H = L.polygon([
				[[0, 0], [0, 40], [40, 40], [40, 0]],
				[[10, 10], [10, 30], [30, 30], [30, 10]]
			]);
			const K = L.polygon([[10, 10], [10, 30], [20, 30], [20, 10]]);
			const g = L.featureGroup([H, K]).addTo(map);
			const topology = [[
				{layer: H, ring: 1, vertices: [0, 1]},
				{layer: K, ring: 0, vertices: [0, 1]}
			]];
			const edit = new L.EditToolbar.Edit(map, {featureGroup: g, topology});
			edit.enable();

			equal(H.editing._verticesHandlers.length, 2, 'holed polygon has outer + hole handlers');
			const hHole = H.editing._verticesHandlers[1];
			equal(hHole._ringIndex, 1, 'second handler is the hole ring');
			equal(hHole._markers.length, 4, 'hole ring has four vertex handles');

			const m = hHole._markers[1]; // hole idx1 = [10,30]
			m.fire('dragstart');
			m.setLatLng([12, 32]);
			m.fire('drag');
			m.fire('dragend');

			deepEqual(ringCoords(H, 1)[1], [12, 32], 'hole chain vertex moved');
			deepEqual(ringCoords(H, 0), [[0, 0], [0, 40], [40, 40], [40, 0]], 'outer ring untouched');
			deepEqual(ringCoords(K, 0)[1], [12, 32], 'peer outer chain follows hole chain');
			equal(edit._topoSession.lastError, null, 'hole edit keeps polygon valid');

			edit.disable();
			map.remove();
		}

		// Middle-click insert is coordinated: reversed member gets the new
		// vertex at the mapped position and keeps working with its handles.
		{
			const map = makeMap();
			const fx = fixtures();
			const g = L.featureGroup([fx.A, fx.B]).addTo(map);
			const edit = new L.EditToolbar.Edit(map, {
				featureGroup: g, topology: [G_AB(fx.A, fx.B)], selectedPathOptions: {maintainColor: true}
			});
			edit.enable();

			const hA = fx.A.editing._verticesHandlers[0];
			const middle = hA._markers[1]._middleRight; // edge A1-A2, midpoint [5,10]
			middle.fire('click');

			equal(fx.A.getLatLngs()[0].length, 5, 'source ring inserted one vertex');
			deepEqual(ringCoords(fx.A, 0)[2], [5, 10], 'inserted source coordinate is the edge midpoint');
			equal(fx.B.getLatLngs()[0].length, 5, 'reversed member ring also grew');
			deepEqual(ringCoords(fx.B, 0)[0], [5, 10], 'reversed member insert lands at mapped cyclic position');
			const hB = fx.B.editing._verticesHandlers[0];
			equal(hB._markers.length, 5, 'peer handles rebuilt with the inserted vertex');
			deepEqual([hB._markers[0].getLatLng().lat, hB._markers[0].getLatLng().lng], [5, 10],
				'new peer handle sits on the inserted point');

			// Continue with existing handles after the structural edit.
			const newA = hA._markers[2]; // the inserted source vertex
			newA.fire('dragstart');
			newA.setLatLng([6, 12]);
			newA.fire('drag');
			newA.fire('dragend');
			deepEqual(ringCoords(fx.A, 0)[2], [6, 12], 'dragging inserted source vertex works');
			deepEqual(ringCoords(fx.B, 0)[0], [6, 12], 'inserted peer vertex follows');

			edit.disable();
			map.remove();
		}

		// Vertex delete is coordinated for a three-vertex chain that remains
		// a valid two-vertex chain.
		{
			const map = makeMap();
			const A = L.polygon([[0, 0], [0, 10], [10, 10], [10, 0]]);
			// B arc B0=(10,10) B1=(0,10) B2=(0,0) is the reversed A[0,1,2] chain.
			const B = L.polygon([[10, 10], [0, 10], [0, 0], [10, -10], [20, 0]]);
			const g = L.featureGroup([A, B]).addTo(map);
			const topology = [[
				{layer: A, ring: 0, vertices: [0, 1, 2]},
				{layer: B, ring: 0, vertices: [0, 1, 2]}
			]];
			const edit = new L.EditToolbar.Edit(map, {featureGroup: g, topology});
			edit.enable();

			const hA = A.editing._verticesHandlers[0];
			hA._markers[1].fire('click'); // delete middle chain vertex A1

			equal(A.getLatLngs()[0].length, 3, 'source ring lost one vertex');
			deepEqual(coords(A), [[[0, 0], [10, 10], [10, 0]]], 'source ring now triangle');
			equal(B.getLatLngs()[0].length, 4, 'peer ring lost the mapped vertex');
			deepEqual(coords(B), [[[10, 10], [0, 0], [10, -10], [20, 0]]], 'peer ring deletion mapped correctly');
			const cA = edit._topoSession.model.chains[0];
			const cB = edit._topoSession.model.chains[1];
			equal(cA.seq.length, 2, 'source chain keeps two vertices');
			equal(cB.seq.length, 2, 'peer chain keeps two vertices');
			equal(edit._topoSession.lastError, null, 'deletion candidate accepted as valid');

			edit.disable();
			map.remove();
		}
	});

	/* ============================ validity ============================ */

	await group('validity', async function () {
		// Pure geometry rules on production validators.
		{
			const validSquare = L.polygon([[0, 0], [0, 10], [10, 10], [10, 0]]);
			equal(L.Topology.Geom.validateLayer(validSquare), null, 'square is valid');

			const validTriangle = L.polygon([[0, 0], [0, 10], [10, 0]]);
			equal(L.Topology.Geom.validateLayer(validTriangle), null, 'triangle is valid');

			const zeroArea = L.polygon([[0, 0], [0, 10], [0, 20]]);
			check(/zero area/.test(L.Topology.Geom.validateLayer(zeroArea)), 'collinear ring has zero area');

			const tooFewDistinct = L.polygon([[0, 0], [0, 0], [1, 1]]);
			check(/distinct/.test(L.Topology.Geom.validateLayer(tooFewDistinct)), 'duplicate vertices rejected');

			// Asymmetric bowtie: crossing edges with nonzero signed area.
			const bowtie = L.polygon([[0, 0], [10, 10], [0, 10], [12, 0]]);
			check(/self-intersect/.test(L.Topology.Geom.validateLayer(bowtie)), 'bowtie self-intersection rejected');

			const holed = L.polygon([
				[[0, 0], [0, 40], [40, 40], [40, 0]],
				[[10, 10], [10, 30], [30, 30], [30, 10]]
			]);
			equal(L.Topology.Geom.validateLayer(holed), null, 'strictly contained hole is valid');

			const holeOutside = L.polygon([
				[[0, 0], [0, 40], [40, 40], [40, 0]],
				[[50, 50], [50, 60], [60, 60], [60, 50]]
			]);
			check(/hole is not strictly inside/.test(L.Topology.Geom.validateLayer(holeOutside)),
				'hole outside outer rejected');

			const holeTouching = L.polygon([
				[[0, 0], [0, 40], [40, 40], [40, 0]],
				[[0, 10], [0, 30], [10, 30], [10, 10]]
			]);
			check(/hole is not strictly inside/.test(L.Topology.Geom.validateLayer(holeTouching)),
				'hole touching outer ring rejected');

			const overlappingHoles = L.polygon([
				[[0, 0], [0, 100], [100, 100], [100, 0]],
				[[10, 10], [10, 40], [40, 40], [40, 10]],
				[[30, 30], [30, 60], [60, 60], [60, 30]]
			]);
			check(/holes overlap/.test(L.Topology.Geom.validateLayer(overlappingHoles)),
				'overlapping holes rejected');

			const nestedHoles = L.polygon([
				[[0, 0], [0, 100], [100, 100], [100, 0]],
				[[10, 10], [10, 80], [80, 80], [80, 10]],
				[[30, 30], [30, 50], [50, 50], [50, 30]]
			]);
			check(/holes overlap/.test(L.Topology.Geom.validateLayer(nestedHoles)),
				'nested holes rejected');

			// Ring orientation is unrestricted: clockwise square valid.
			const cw = L.polygon([[0, 0], [10, 0], [10, 10], [0, 10]]);
			equal(L.Topology.Geom.validateLayer(cw), null, 'opposite ring orientation accepted');
		}

		// End-to-end: dragging a shared chain so the holed member's hole
		// constraint fails rejects the whole connected group and restores
		// coordinates, the dragged handle and edited state.
		{
			const map = makeMap();
			const fx = fixtures();
			const g = L.featureGroup([fx.A, fx.H]).addTo(map);
			const topology = [G_AH(fx.A, fx.H)];
			let events = 0;
			map.on(L.Draw.Event.EDITVERTEX, function () { events++; });
			const edit = new L.EditToolbar.Edit(map, {
				featureGroup: g, topology: topology, selectedPathOptions: {maintainColor: true}
			});
			edit.enable();

			const hA = fx.A.editing._verticesHandlers[0];
			const mShared = hA._markers[2]; // A2 drives H[1]
			mShared.fire('dragstart');
			mShared.setLatLng([19, 10]); // tilts H outer edge through its hole
			mShared.fire('drag');
			mShared.fire('dragend');

			check(/hole is not strictly inside/.test(edit._topoSession.lastError || ''),
				'rejection reason is the hole constraint: ' + edit._topoSession.lastError);
			deepEqual(coords(fx.A), [[[0, 0], [0, 10], [10, 10], [10, 0]]], 'A restored to gesture start');
			deepEqual(coords(fx.H), [
				[[10, 0], [10, 10], [20, 10], [20, 0]],
				[[12, 2], [12, 8], [18, 8], [18, 2]]
			], 'H outer and hole restored');
			equal(events, 0, 'illegal candidate emits no draw:editvertex');
			equal(fx.A.edited, false, 'A edited flag reset on rejection');
			equal(fx.H.edited, false, 'H edited flag reset on rejection');
			equal(mShared.getLatLng().lat, 10, 'dragged marker handle restored in place');
			equal(mShared.getLatLng().lng, 10, 'dragged marker handle restored in place');
			equal(hA._markers.length, 4, 'source handles still complete');
			equal(edit.undo(), false, 'rejected gesture adds no history step');

			edit.disable();
			map.remove();
		}

		// End-to-end: deleting a chain vertex when the chain would drop below
		// two vertices rejects the whole group.
		{
			const map = makeMap();
			const fx = fixtures();
			const g = L.featureGroup([fx.A, fx.B]).addTo(map);
			const topology = [G_AB(fx.A, fx.B)];
			let events = 0;
			map.on(L.Draw.Event.EDITVERTEX, function () { events++; });
			const edit = new L.EditToolbar.Edit(map, {featureGroup: g, topology});
			edit.enable();

			const hA = fx.A.editing._verticesHandlers[0];
			hA._markers[1].fire('click'); // delete A1: chain [1,2] would become length 1

			check(/at least two vertices/.test(edit._topoSession.lastError || ''),
				'chain min-length rejection: ' + edit._topoSession.lastError);
			deepEqual(coords(fx.A), [[[0, 0], [0, 10], [10, 10], [10, 0]]], 'A deletion rolled back');
			deepEqual(coords(fx.B), [[[0, 10], [0, 20], [10, 20], [10, 10]]], 'B deletion rolled back');
			equal(events, 0, 'delete rejection emits no completion event');
			equal(fx.A.editing._verticesHandlers[0]._markers.length, 4, 'A handles restored');
			equal(fx.B.editing._verticesHandlers[0]._markers.length, 4, 'B handles restored');

			edit.disable();
			map.remove();
		}

		// Mid-drag preview is live and consistent; completion fires only at end.
		{
			const map = makeMap();
			const fx = fixtures();
			const g = L.featureGroup([fx.A, fx.B]).addTo(map);
			const topology = [G_AB(fx.A, fx.B)];
			let events = 0;
			let seenAtEvent = null;
			map.on(L.Draw.Event.EDITVERTEX, function () {
				events++;
				seenAtEvent = ringCoords(fx.B, 0)[0].slice();
			});
			const edit = new L.EditToolbar.Edit(map, {featureGroup: g, topology});
			edit.enable();

			const hA = fx.A.editing._verticesHandlers[0];
			const m = hA._markers[1];
			m.fire('dragstart');
			m.setLatLng([3, 12]);
			m.fire('drag');

			deepEqual(ringCoords(fx.B, 0)[0], [3, 12], 'sibling preview updated during drag');
			equal(events, 0, 'no completion event during drag preview');
			check(!!fx.B._path && typeof fx.B._path.getAttribute === 'function' &&
				!!fx.B._path.getAttribute('d'), 'sibling SVG path redrawn for preview');

			m.fire('dragend');
			equal(events, 1, 'exactly one completion event at drag end');
			deepEqual(seenAtEvent, [3, 12], 'listeners observe the already-consistent group');

			edit.disable();
			map.remove();
		}
	});

	/* ============================ history ============================ */

	await group('history', async function () {
		// Fresh session has no records.
		{
			const map = makeMap();
			const fx = fixtures();
			const g = L.featureGroup([fx.A, fx.B]).addTo(map);
			const edit = new L.EditToolbar.Edit(map, {featureGroup: g, topology: [G_AB(fx.A, fx.B)]});
			edit.enable();
			equal(edit.undo(), false, 'undo with no history returns false');
			equal(edit.redo(), false, 'redo with no history returns false');
			edit.disable();
			map.remove();
		}

		// One drag step restores outer rings, chains and handles together;
		// redo re-applies; history bounds report false at the ends.
		{
			const map = makeMap();
			const fx = fixtures();
			const g = L.featureGroup([fx.A, fx.B]).addTo(map);
			const edit = new L.EditToolbar.Edit(map, {
				featureGroup: g, topology: [G_AB(fx.A, fx.B)], selectedPathOptions: {maintainColor: true}
			});
			edit.enable();

			let m = fx.A.editing._verticesHandlers[0]._markers[1];
			m.fire('dragstart'); m.setLatLng([2, 11]); m.fire('drag'); m.fire('dragend');
			deepEqual(ringCoords(fx.A, 0)[1], [2, 11], 'edit applied');

			equal(edit.undo(), true, 'undo returns true');
			deepEqual(coords(fx.A), [[[0, 0], [0, 10], [10, 10], [10, 0]]], 'A restored by undo');
			deepEqual(coords(fx.B), [[[0, 10], [0, 20], [10, 20], [10, 10]]], 'B restored by undo');
			equal(fx.A.edited, false, 'A edited flag cleared back to initial');
			equal(fx.B.edited, false, 'B edited flag cleared back to initial');
			equal(fx.A.editing._verticesHandlers[0]._markers.length, 4, 'A handles restored');
			equal(fx.B.editing._verticesHandlers[0]._markers.length, 4, 'B handles restored');
			equal(edit.undo(), false, 'second undo has no record');

			// Handles remain operational after undo and linkage still works.
			m = fx.A.editing._verticesHandlers[0]._markers[1];
			m.fire('dragstart'); m.setLatLng([4, 13]); m.fire('drag'); m.fire('dragend');
			deepEqual(ringCoords(fx.B, 0)[0], [4, 13], 'chain linkage works after undo');
			// That new edit truncated nothing relevant; undo it to reach initial.
			equal(edit.undo(), true);
			deepEqual(ringCoords(fx.A, 0)[1], [0, 10], 'back to initial after second undo');

			equal(edit.redo(), true, 'redo re-applies the last undone step');
			deepEqual(ringCoords(fx.A, 0)[1], [4, 13], 'redo restores A');
			deepEqual(ringCoords(fx.B, 0)[0], [4, 13], 'redo restores linked B');
			equal(edit.redo(), false, 'no more redo records');

			edit.disable();
			map.remove();
		}

		// Insert is one history step; undo removes the inserted vertex from
		// every ring and rebuilds handles; redo restores the structure.
		{
			const map = makeMap();
			const fx = fixtures();
			const g = L.featureGroup([fx.A, fx.B]).addTo(map);
			const edit = new L.EditToolbar.Edit(map, {featureGroup: g, topology: [G_AB(fx.A, fx.B)]});
			edit.enable();

			fx.A.editing._verticesHandlers[0]._markers[1]._middleRight.fire('click');
			equal(fx.A.getLatLngs()[0].length, 5, 'insert accepted');
			equal(fx.B.getLatLngs()[0].length, 5, 'peer insert accepted');

			equal(edit.undo(), true, 'insert undo true');
			equal(fx.A.getLatLngs()[0].length, 4, 'A insertion undone');
			equal(fx.B.getLatLngs()[0].length, 4, 'B insertion undone');
			equal(fx.A.editing._verticesHandlers[0]._markers.length, 4, 'A handles rebuilt to four');
			equal(fx.B.editing._verticesHandlers[0]._markers.length, 4, 'B handles rebuilt to four');
			deepEqual(ringCoords(fx.B, 0)[0], [0, 10], 'B insert position removed');

			equal(edit.redo(), true, 'insert redo true');
			equal(fx.A.getLatLngs()[0].length, 5, 'A five vertices after redo');
			equal(fx.B.getLatLngs()[0].length, 5, 'B five vertices after redo');
			deepEqual(ringCoords(fx.B, 0)[0], [5, 10], 'redone insert coordinate restored');
			equal(fx.A.editing._verticesHandlers[0]._markers.length, 5, 'A handles rebuilt to five after redo');
			equal(fx.B.editing._verticesHandlers[0]._markers.length, 5, 'B handles rebuilt to five after redo');

			edit.disable();
			map.remove();
		}

		// After undoing an insert, existing handles still drive coordinated
		// edits without re-passing index configuration.
		{
			const map = makeMap();
			const fx = fixtures();
			const g = L.featureGroup([fx.A, fx.B]).addTo(map);
			const edit = new L.EditToolbar.Edit(map, {featureGroup: g, topology: [G_AB(fx.A, fx.B)]});
			edit.enable();

			fx.A.editing._verticesHandlers[0]._markers[1]._middleRight.fire('click');
			equal(edit.undo(), true, 'insert undone');
			const m1 = fx.A.editing._verticesHandlers[0]._markers[1];
			m1.fire('dragstart'); m1.setLatLng([7, 7]); m1.fire('drag'); m1.fire('dragend');
			deepEqual(ringCoords(fx.A, 0)[1], [7, 7], 'drag after insert-undo works on source');
			deepEqual(ringCoords(fx.B, 0)[0], [7, 7], 'linkage works after insert-undo');
			equal(edit.undo(), true, 'the post-undo drag is itself one history step');
			deepEqual(ringCoords(fx.B, 0)[0], [0, 10], 'post-undo drag reverted');

			edit.disable();
			map.remove();
		}

		// Delete of a three-vertex chain is one step covering both rings.
		{
			const map = makeMap();
			const A = L.polygon([[0, 0], [0, 10], [10, 10], [10, 0]]);
			const B = L.polygon([[10, 10], [0, 10], [0, 0], [10, -10], [20, 0]]);
			const g = L.featureGroup([A, B]).addTo(map);
			const edit = new L.EditToolbar.Edit(map, {
				featureGroup: g, topology: [[
					{layer: A, ring: 0, vertices: [0, 1, 2]},
					{layer: B, ring: 0, vertices: [0, 1, 2]}
				]]
			});
			edit.enable();

			A.editing._verticesHandlers[0]._markers[1].fire('click');
			equal(A.getLatLngs()[0].length, 3, 'delete accepted');
			equal(B.getLatLngs()[0].length, 4, 'peer delete accepted');

			equal(edit.undo(), true, 'delete undo true');
			equal(A.getLatLngs()[0].length, 4, 'A deletion undone');
			equal(B.getLatLngs()[0].length, 5, 'B deletion undone');
			deepEqual(coords(A), [[[0, 0], [0, 10], [10, 10], [10, 0]]], 'A original coords restored');

			equal(edit.redo(), true, 'delete redo true');
			equal(A.getLatLngs()[0].length, 3, 'A deletion redone');
			equal(B.getLatLngs()[0].length, 4, 'B deletion redone');

			edit.disable();
			map.remove();
		}

		// A new accepted edit after undo truncates the redo branch.
		{
			const map = makeMap();
			const fx = fixtures();
			const g = L.featureGroup([fx.A, fx.B]).addTo(map);
			const edit = new L.EditToolbar.Edit(map, {featureGroup: g, topology: [G_AB(fx.A, fx.B)]});
			edit.enable();

			let m = fx.A.editing._verticesHandlers[0]._markers[1];
			m.fire('dragstart'); m.setLatLng([2, 11]); m.fire('drag'); m.fire('dragend'); // edit 1
			equal(edit.undo(), true, 'undo edit 1');
			check(edit._topoSession.canRedo(), 'redo branch holds edit 1 after undo');

			m = fx.A.editing._verticesHandlers[0]._markers[1];
			m.fire('dragstart'); m.setLatLng([3, 12]); m.fire('drag'); m.fire('dragend'); // edit 2 (new branch)
			equal(edit.redo(), false, 'redo branch truncated by new accepted edit');
			equal(edit.undo(), true, 'undo edit 2 returns to its start (initial)');
			deepEqual(ringCoords(fx.A, 0)[1], [0, 10], 'history now follows the new branch');
			equal(edit.undo(), false, 'no older record on the new branch');

			edit.disable();
			map.remove();
		}

		// A rejected illegal attempt must not clear the redo branch.
		{
			const map = makeMap();
			const fx = fixtures();
			const g = L.featureGroup([fx.A, fx.B]).addTo(map);
			const edit = new L.EditToolbar.Edit(map, {featureGroup: g, topology: [G_AB(fx.A, fx.B)]});
			edit.enable();

			const m1 = fx.A.editing._verticesHandlers[0]._markers[1];
			m1.fire('dragstart'); m1.setLatLng([2, 11]); m1.fire('drag'); m1.fire('dragend');
			equal(edit.undo(), true, 'accepted edit undone');

			// Illegal candidate: drag A0 onto A2 (non-adjacent touch -> self-intersection).
			const m0 = fx.A.editing._verticesHandlers[0]._markers[0];
			m0.fire('dragstart'); m0.setLatLng([10, 10]); m0.fire('drag'); m0.fire('dragend');
			check(edit._topoSession.lastError !== null, 'illegal attempt rejected');

			equal(edit.redo(), true, 'redo branch survived the rejection');
			deepEqual(ringCoords(fx.A, 0)[1], [2, 11], 'redone accepted edit restored');
			deepEqual(ringCoords(fx.B, 0)[0], [2, 11], 'linked B restored through redo');

			edit.disable();
			map.remove();
		}

		// Save's draw:edited lists exactly the changed, still-grouped layers once.
		{
			const map = makeMap();
			const fx = fixtures();
			const g = L.featureGroup([fx.A, fx.B, fx.U]).addTo(map);
			let saved = null;
			map.on(L.Draw.Event.EDITED, function (e) { saved = e.layers.getLayers(); });
			const edit = new L.EditToolbar.Edit(map, {
				featureGroup: g, topology: [G_AB(fx.A, fx.B)], selectedPathOptions: {maintainColor: true}
			});
			edit.enable();

			const m = fx.A.editing._verticesHandlers[0]._markers[1];
			m.fire('dragstart'); m.setLatLng([2, 11]); m.fire('drag'); m.fire('dragend');
			edit.save();

			equal(saved.length, 2, 'draw:edited contains two changed layers');
			check(saved.indexOf(fx.A) !== -1, 'A in draw:edited');
			check(saved.indexOf(fx.B) !== -1, 'B in draw:edited');
			check(saved.indexOf(fx.U) === -1, 'unbound same-coordinate U excluded');
			equal(fx.A.edited, false, 'A edited flag reset after save');
			equal(fx.B.edited, false, 'B edited flag reset after save');
			equal(fx.U.edited, undefined, 'U never flagged');

			edit.disable();
			map.remove();
		}

		// Save after undo-to-initial emits an empty edited group.
		{
			const map = makeMap();
			const fx = fixtures();
			const g = L.featureGroup([fx.A, fx.B]).addTo(map);
			let saved = null;
			map.on(L.Draw.Event.EDITED, function (e) { saved = e.layers.getLayers(); });
			const edit = new L.EditToolbar.Edit(map, {featureGroup: g, topology: [G_AB(fx.A, fx.B)]});
			edit.enable();

			const m = fx.A.editing._verticesHandlers[0]._markers[1];
			m.fire('dragstart'); m.setLatLng([2, 11]); m.fire('drag'); m.fire('dragend');
			equal(edit.undo(), true, 'undo back to initial');
			edit.save();
			equal(saved.length, 0, 'no layers changed relative to session start');

			edit.disable();
			map.remove();
		}

		// revertLayers (Cancel machinery) wipes the whole session including
		// operations that were undone and redone.
		{
			const map = makeMap();
			const fx = fixtures();
			const g = L.featureGroup([fx.A, fx.B]).addTo(map);
			const edit = new L.EditToolbar.Edit(map, {featureGroup: g, topology: [G_AB(fx.A, fx.B)]});
			edit.enable();

			const m = fx.A.editing._verticesHandlers[0]._markers[1];
			m.fire('dragstart'); m.setLatLng([2, 11]); m.fire('drag'); m.fire('dragend');
			edit.undo();
			edit.redo();
			edit.revertLayers();

			deepEqual(coords(fx.A), [[[0, 0], [0, 10], [10, 10], [10, 0]]], 'A reverted to first-entry coords');
			deepEqual(coords(fx.B), [[[0, 10], [0, 20], [10, 20], [10, 10]]], 'B reverted to first-entry coords');
			equal(fx.A.edited, false, 'A edited cleared by revert');
			equal(edit.undo(), false, 'history cleared by revert');
			equal(edit.redo(), false, 'redo cleared by revert');

			edit.disable();
			map.remove();
		}
	});

	/* ============================ lifecycle ============================ */

	await group('lifecycle', async function () {
		// Removing a member mid-gesture aborts the gesture, restores the
		// preview, keeps the last accepted coordinates and clears history.
		{
			const map = makeMap();
			const fx = fixtures();
			const g = L.featureGroup([fx.A, fx.B]).addTo(map);
			const edit = new L.EditToolbar.Edit(map, {
				featureGroup: g, topology: [G_AB(fx.A, fx.B)], selectedPathOptions: {maintainColor: true}
			});
			edit.enable();

			// One accepted step first.
			let m = fx.A.editing._verticesHandlers[0]._markers[1];
			m.fire('dragstart'); m.setLatLng([1, 11]); m.fire('drag'); m.fire('dragend');
			deepEqual(ringCoords(fx.B, 0)[0], [1, 11], 'accepted step propagated');
			equal(edit._topoSession._undo.length, 1, 'one history record');

			// Start another drag and move the preview, then remove the sibling.
			m = fx.A.editing._verticesHandlers[0]._markers[1];
			m.fire('dragstart');
			m.setLatLng([9, 9]);
			m.fire('drag');
			deepEqual(ringCoords(fx.A, 0)[1], [9, 9], 'preview shown before remove');
			g.removeLayer(fx.B);

			deepEqual(ringCoords(fx.A, 0)[1], [1, 11], 'source preview restored to last accepted');
			deepEqual(ringCoords(fx.B, 0)[0], [1, 11], 'removed sibling preview restored too');
			equal(edit.undo(), false, 'undo history cleared on remove');
			equal(edit.redo(), false, 'redo history cleared on remove');
			equal(g.hasLayer(fx.B), false, 'B out of featureGroup');
			equal(fx.B.editing.enabled(), false, 'removed layer editing torn down');

			edit.disable();
			map.remove();
		}

		// Removing the gesture source itself also restores its preview.
		{
			const map = makeMap();
			const fx = fixtures();
			const g = L.featureGroup([fx.A, fx.B]).addTo(map);
			const edit = new L.EditToolbar.Edit(map, {featureGroup: g, topology: [G_AB(fx.A, fx.B)]});
			edit.enable();

			const m = fx.A.editing._verticesHandlers[0]._markers[1];
			m.fire('dragstart');
			m.setLatLng([9, 9]);
			m.fire('drag');
			g.removeLayer(fx.A);

			deepEqual(ringCoords(fx.A, 0)[1], [0, 10], 'removed source restored to session-start coords');
			equal(edit.undo(), false, 'history cleared');

			edit.disable();
			map.remove();
		}

		// Re-adding an unchanged member restores chain association and linkage.
		{
			const map = makeMap();
			const fx = fixtures();
			const g = L.featureGroup([fx.A, fx.B]).addTo(map);
			const edit = new L.EditToolbar.Edit(map, {featureGroup: g, topology: [G_AB(fx.A, fx.B)]});
			edit.enable();

			const m1 = fx.A.editing._verticesHandlers[0]._markers[1];
			m1.fire('dragstart'); m1.setLatLng([1, 11]); m1.fire('drag'); m1.fire('dragend');

			g.removeLayer(fx.B);
			g.addLayer(fx.B);

			const cB = edit._topoSession.model.allChainsOfLayer(fx.B)[0];
			equal(cB.inGroup, true, 'B back in group model');
			equal(cB.linked, true, 'unchanged chain re-associated');
			equal(cB.independent, false, 'not marked independent');
			equal(fx.B.editing.enabled(), true, 'B handles re-enabled on add');

			const m2 = fx.A.editing._verticesHandlers[0]._markers[1];
			m2.fire('dragstart'); m2.setLatLng([3, 12]); m2.fire('drag'); m2.fire('dragend');
			deepEqual(ringCoords(fx.B, 0)[0], [3, 12], 'linkage resumed after re-add');

			edit.disable();
			map.remove();
		}

		// Re-adding a member whose chain polyline changed keeps it independent
		// for the rest of the session and never overwrites its coordinates.
		{
			const map = makeMap();
			const fx = fixtures();
			const g = L.featureGroup([fx.A, fx.B]).addTo(map);
			const edit = new L.EditToolbar.Edit(map, {featureGroup: g, topology: [G_AB(fx.A, fx.B)]});
			edit.enable();

			g.removeLayer(fx.B);
			// Mutate a vertex OF the maintained chain (B ring indices [3,0]):
			// B0 (chain endpoint) moves from [0,10] to [0,50].
			fx.B.setLatLngs([[0, 50], [0, 20], [10, 20], [10, 10]]);
			g.addLayer(fx.B);

			const cB = edit._topoSession.model.allChainsOfLayer(fx.B)[0];
			equal(cB.linked, false, 'changed chain not re-associated');
			equal(cB.independent, true, 'member stays independent for the session');

			const m = fx.A.editing._verticesHandlers[0]._markers[1];
			m.fire('dragstart'); m.setLatLng([4, 13]); m.fire('drag'); m.fire('dragend');
			deepEqual(ringCoords(fx.A, 0)[1], [4, 13], 'A still edits through its chain');
			deepEqual(coords(fx.B), [[[0, 50], [0, 20], [10, 20], [10, 10]]],
				'independent B coordinates never overwritten');

			edit.disable();
			map.remove();
		}

		// A detached member does not participate in propagation/validation.
		{
			const map = makeMap();
			const fx = fixtures();
			const g = L.featureGroup([fx.A, fx.B]).addTo(map);
			const edit = new L.EditToolbar.Edit(map, {featureGroup: g, topology: [G_AB(fx.A, fx.B)]});
			edit.enable();

			g.removeLayer(fx.B);
			const m = fx.A.editing._verticesHandlers[0]._markers[1];
			m.fire('dragstart'); m.setLatLng([2, 11]); m.fire('drag'); m.fire('dragend');

			deepEqual(coords(fx.B), [[[0, 10], [0, 20], [10, 20], [10, 10]]],
				'detached B untouched by later A gesture');
			equal(edit._topoSession.lastError, null, 'A candidate valid without detached B');

			edit.disable();
			map.remove();
		}

		// The original toolbar Cancel button reverts first-entry coordinates
		// even for a layer removed during the session.
		{
			const map = makeMap();
			const fx = fixtures();
			const g = L.featureGroup([fx.A, fx.B]).addTo(map);
			const toolbar = new L.EditToolbar({
				featureGroup: g,
				topology: [G_AB(fx.A, fx.B)],
				selectedPathOptions: {maintainColor: true}
			});
			toolbar.addToolbar(map);
			toolbar._modes.edit.button.click(); // real DOM click -> handler.enable
			equal(toolbar.enabled(), true, 'toolbar edit mode activated via button');

			const edit = toolbar._activeMode.handler;
			const m = fx.A.editing._verticesHandlers[0]._markers[1];
			m.fire('dragstart'); m.setLatLng([1, 11]); m.fire('drag'); m.fire('dragend');

			g.removeLayer(fx.B); // B now outside the group but known to the session
			deepEqual(ringCoords(fx.B, 0)[0], [1, 11], 'B carries accepted edit before cancel');

			const cancelLink = Array.prototype.slice
				.call(toolbar._actionsContainer.querySelectorAll('a'))
				.find(function (a) { return /Cancel/i.test(a.textContent || a.title || ''); });
			check(!!cancelLink, 'original Cancel action button present');
			cancelLink.click(); // real DOM click -> EditToolbar.disable -> revertLayers

			equal(toolbar.enabled(), false, 'toolbar closed by Cancel');
			deepEqual(coords(fx.A), [[[0, 0], [0, 10], [10, 10], [10, 0]]], 'A restored to first entry by Cancel');
			deepEqual(coords(fx.B), [[[0, 10], [0, 20], [10, 20], [10, 10]]],
				'removed B also restored to first entry by Cancel');

			toolbar.removeToolbar();
			map.remove();
		}

		// Save then close/reopen: no stale history or handle listeners; the
		// fresh session records exactly one event per gesture.
		{
			const map = makeMap();
			const fx = fixtures();
			const g = L.featureGroup([fx.A, fx.B]).addTo(map);
			let events = 0;
			map.on(L.Draw.Event.EDITVERTEX, function () { events++; });
			const edit = new L.EditToolbar.Edit(map, {featureGroup: g, topology: [G_AB(fx.A, fx.B)]});
			edit.enable();

			const m1 = fx.A.editing._verticesHandlers[0]._markers[1];
			m1.fire('dragstart'); m1.setLatLng([2, 11]); m1.fire('drag'); m1.fire('dragend');
			edit.save();
			edit.disable();
			equal(events, 1, 'one event before close');

			edit.enable(); // reopen same handler instance
			equal(edit.undo(), false, 'reopened session has no history');
			equal(fx.A.editing._verticesHandlers[0]._markers.length, 4, 'fresh handles after reopen');

			const m2 = fx.A.editing._verticesHandlers[0]._markers[1];
			m2.fire('dragstart'); m2.setLatLng([5, 5]); m2.fire('drag'); m2.fire('dragend');
			equal(events, 2, 'exactly one new event after reopen (no stale listeners)');
			deepEqual(ringCoords(fx.B, 0)[0], [5, 5], 'topology still coordinated after save-reopen');

			edit.disable();
			map.remove();
		}

		// Cancel then close/reopen starts from the initial coordinates with a
		// clean history and working handles.
		{
			const map = makeMap();
			const fx = fixtures();
			const g = L.featureGroup([fx.A, fx.B]).addTo(map);
			const edit = new L.EditToolbar.Edit(map, {featureGroup: g, topology: [G_AB(fx.A, fx.B)]});
			edit.enable();

			const m1 = fx.A.editing._verticesHandlers[0]._markers[1];
			m1.fire('dragstart'); m1.setLatLng([9, 9]); m1.fire('drag'); m1.fire('dragend');
			edit.revertLayers();
			edit.disable();
			deepEqual(ringCoords(fx.A, 0)[1], [0, 10], 'cancel restored initial');

			edit.enable();
			equal(edit.undo(), false, 'fresh history after cancel-reopen');
			equal(fx.A.editing._verticesHandlers[0]._markers.length, 4, 'handles recreated');
			const m2 = fx.A.editing._verticesHandlers[0]._markers[1];
			m2.fire('dragstart'); m2.setLatLng([3, 12]); m2.fire('drag'); m2.fire('dragend');
			deepEqual(ringCoords(fx.B, 0)[0], [3, 12], 'editing works after cancel-reopen');

			edit.disable();
			map.remove();
		}

		// Control.Draw forwards edit.topology to the real edit handler and the
		// original toolbar Save button drives the topology session.
		{
			const map = makeMap();
			const fx = fixtures();
			const g = L.featureGroup([fx.A, fx.B, fx.U]).addTo(map);
			const topology = [G_AB(fx.A, fx.B)];
			let saved = null;
			map.on(L.Draw.Event.EDITED, function (e) { saved = e.layers.getLayers(); });

			const control = new L.Control.Draw({
				draw: false,
				edit: {featureGroup: g, topology: topology, remove: false}
			});
			map.addControl(control);
			const toolbar = control._toolbars.edit;
			equal(toolbar._modes.edit.handler.options.topology, topology,
				'Control.Draw edit config passes topology to handler');

			toolbar._modes.edit.button.click();
			equal(toolbar.enabled(), true, 'Control.Draw edit button opens session');

			const edit = toolbar._activeMode.handler;
			const m = fx.A.editing._verticesHandlers[0]._markers[1];
			m.fire('dragstart'); m.setLatLng([2, 11]); m.fire('drag'); m.fire('dragend');

			const saveLink = Array.prototype.slice
				.call(toolbar._actionsContainer.querySelectorAll('a'))
				.find(function (a) { return /Save/i.test(a.textContent || a.title || ''); });
			check(!!saveLink, 'original Save action button present');
			saveLink.click();

			equal(toolbar.enabled(), false, 'Save closes the toolbar');
			equal(saved.length, 2, 'toolbar Save emits edited A and B');
			check(saved.indexOf(fx.A) !== -1 && saved.indexOf(fx.B) !== -1, 'saved layers are the chain members');
			check(saved.indexOf(fx.U) === -1, 'unbound duplicate not saved as edited');

			control.remove();
			map.remove();
		}

		// The offline browser example exists and references local assets only.
		{
			const examplePath = path.join(__dirname, '..', 'examples', 'topology.html');
			const html = fs.readFileSync(examplePath, 'utf8');
			check(html.length > 2000, 'examples/topology.html is non-trivial');
			check(/topology/.test(html), 'example mentions topology');
			check(/node_modules\/leaflet\/dist\/leaflet\.css/.test(html), 'example loads local Leaflet CSS');
			check(/node_modules\/leaflet\/dist\/leaflet\.js/.test(html), 'example loads local Leaflet JS');
			check(/src\/leaflet\.draw\.css/.test(html), 'example loads local Leaflet.draw CSS');
			check(/src\/edit\/handler\/Topology\.js/.test(html), 'example loads the topology module');
			check(/src\/edit\/handler\/EditToolbar\.Edit\.js/.test(html), 'example loads the edit toolbar handler');
			check(!/tileLayer|https?:\/\/[^\s"']*(tile|openstreetmap|cartodb|cloudmade)/i.test(html),
				'example loads no online tile service');
		}
	});
};
