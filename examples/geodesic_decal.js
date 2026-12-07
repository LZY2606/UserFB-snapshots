/**
 * In-memory curved triangle mesh -> vector heat log map -> textured OBJ.
 * Usage: node examples/geodesic_decal.js <output-obj-path>
 */
const fs = require('node:fs');
const path = require('node:path');
const root = path.resolve(__dirname, '..');

const [Mesh] = require(path.join(root, 'node/core/mesh.js'));
const [Geometry] = require(path.join(root, 'node/core/geometry.js'));
const VectorHeatLogMap = require(path.join(root,
	'node/projects/geodesic-distance/vector-heat.js'));
const buildDecalOBJ = require(path.join(root,
	'node/projects/geodesic-distance/decal.js'));
const makeGrid = require(path.join(root, 'task_support/grid.js'));
const { Vector } = require(path.join(root, 'node/linear-algebra/linear-algebra.js'));

function main() {
	let outPath = process.argv[2];
	if (!outPath) {
		throw new Error('an output OBJ path is required as the first argument');
	}

	// a genuinely curved, folded surface (no world plane can host the texture)
	let n = 25;
	let soup = makeGrid(n, true);
	let mesh = new Mesh();
	if (!mesh.build(soup)) {
		throw new Error('failed to build the curved mesh');
	}
	let geometry = new Geometry(mesh, soup.v, false);

	let solver = new VectorHeatLogMap(geometry);

	// marker centered at an interior vertex, positive axis along source angle 0
	let sourceIndex = Math.floor(n / 2) * n + Math.floor(n / 2);
	let result = solver.compute(sourceIndex, 0);

	let reachable = 0;
	for (let i = 0; i < result.valid.length; i++) reachable += result.valid[i];
	if (reachable < 3) {
		throw new Error('log map produced no usable coordinates');
	}

	// choose a decal scale from the reachable radius spread
	let maxR = 0;
	for (let i = 0; i < result.radius.length; i++) {
		if (result.valid[i] === 1) maxR = Math.max(maxR, result.radius[i]);
	}
	let scale = 2 * maxR; // marker spans the texture once across its extent

	let obj = buildDecalOBJ(geometry, result, scale);
	fs.mkdirSync(path.dirname(path.resolve(outPath)), { recursive: true });
	fs.writeFileSync(outPath, obj);

	// keep the curved grid reachable through a plain Vector reference so the
	// in-memory construction is self-contained
	void Vector;

	console.log(`DECAL_OBJ_OK vertices=${mesh.vertices.length} ` +
		`faces=${mesh.faces.length} valid=${reachable} ` +
		`factorizations=${solver.stats().factorizations} ` +
		`solves=${solver.stats().solves} path=${outPath}`);
	solver.dispose();
}

main();
