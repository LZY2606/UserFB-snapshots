let fs = require('fs');
let path = require('path');
let LinearAlgebra = require('../node/linear-algebra/linear-algebra.js');
let Vector = LinearAlgebra.Vector;
let Mesh = require('../node/core/mesh.js')[0];
let Geometry = require('../node/core/geometry.js')[0];
let VectorHeatLogMap = require('../node/projects/geodesic-distance/vector-heat.js');
let buildDecalOBJ = require('../node/projects/geodesic-distance/decal.js');

/**
 * Builds a curved, open cylindrical patch (a developable surface) plus a small
 * disconnected triangle. The disconnected component is unreachable from the
 * marker source, so its faces are written with position indices only.
 * @returns {Object} A polygon soup {v, f}.
 */
function buildCurvedSoup() {
	let positions = [];
	let faces = [];

	// Curved cylindrical patch: angle in [0.25, 2.75], height in [-1, 1].
	let nu = 36, nv = 24, radius = 1.2;
	let id = (i, j) => j * (nu + 1) + i;
	for (let j = 0; j <= nv; j++) {
		for (let i = 0; i <= nu; i++) {
			let theta = 0.25 + (2.5 * i) / nu;
			let y = -1 + (2 * j) / nv;
			positions.push(new Vector(radius * Math.cos(theta), y, radius * Math.sin(theta)));
		}
	}
	for (let j = 0; j < nv; j++) {
		for (let i = 0; i < nu; i++) {
			faces.push(id(i, j), id(i + 1, j + 1), id(i + 1, j));
			faces.push(id(i, j), id(i, j + 1), id(i + 1, j + 1));
		}
	}

	// A separate component: a small disconnected grid patch floating away from
	// the cylinder. It needs more than one face, since the halfedge builder
	// rejects a fully isolated single triangle.
	let base = positions.length;
	let m = 4;
	let patchId = (i, j) => base + j * m + i;
	for (let j = 0; j < m; j++) {
		for (let i = 0; i < m; i++) {
			positions.push(new Vector(5 + 0.3 * i, -1 + 0.3 * j, 5));
		}
	}
	for (let j = 0; j < m - 1; j++) {
		for (let i = 0; i < m - 1; i++) {
			faces.push(patchId(i, j), patchId(i + 1, j + 1), patchId(i + 1, j));
			faces.push(patchId(i, j), patchId(i, j + 1), patchId(i + 1, j + 1));
		}
	}

	return { v: positions, f: faces };
}

let outputPath = process.argv[2];
if (!outputPath) {
	console.error('usage: node examples/geodesic_decal.js <output.obj>');
	process.exit(2);
}

let soup = buildCurvedSoup();
let mesh = new Mesh();
if (!mesh.build(soup)) throw new Error('failed to build curved mesh');
let geometry = new Geometry(mesh, soup.v, false);

let solver = new VectorHeatLogMap(geometry);
// Source near the middle of the cylindrical patch (j = 12, i = 18).
let sourceIndex = 12 * (36 + 1) + 18;
let result = solver.compute(sourceIndex, 0);
let obj = buildDecalOBJ(geometry, result, 2.0);

fs.mkdirSync(path.dirname(path.resolve(outputPath)), { recursive: true });
fs.writeFileSync(outputPath, obj);
solver.dispose();

let textured = (obj.match(/^f \d+\/\d/gm) || []).length;
let plain = (obj.match(/^f \d+ \d+ \d+$/gm) || []).length;
console.log(`DECAL_OBJ_WRITTEN path=${outputPath} vertices=${mesh.vertices.length} ` +
	`faces=${mesh.faces.length} textured=${textured} positionOnly=${plain} valid=${result.valid[sourceIndex]}`);
