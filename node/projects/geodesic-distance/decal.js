/**
 * @classdesc Builds an OBJ with per-corner texture coordinates from a vector
 * heat log map. Every valid face gets its own three texture vertices (one per
 * corner) so texture seams are not destroyed by position welding; a face that
 * contains any invalid corner is written with position indices only.
 */

/**
 * Serializes a textured mesh to OBJ text.
 * @param {Object} geometry The core Geometry the log map was computed on.
 * @param {{xy: Float64Array, radius: Float64Array, valid: Uint8Array}} result
 * The log map returned by {@link VectorHeatLogMap#compute}.
 * @param {number} scale Finite positive divisor mapping log coordinates to
 * texture space around the (0.5, 0.5) marker center.
 * @returns {string} OBJ text.
 */
function buildDecalOBJ(geometry, result, scale) {
	if (!geometry || !geometry.mesh || !Array.isArray(geometry.mesh.vertices)) {
		throw new Error('buildDecalOBJ requires a core Geometry');
	}
	if (!result || !(result.xy instanceof Float64Array) ||
		!(result.radius instanceof Float64Array) ||
		!(result.valid instanceof Uint8Array)) {
		throw new Error('buildDecalOBJ requires a VectorHeatLogMap result');
	}
	if (typeof scale !== 'number' || !Number.isFinite(scale) || scale <= 0) {
		throw new Error('scale must be a finite positive number');
	}

	let mesh = geometry.mesh;
	let V = mesh.vertices.length;
	if (result.xy.length !== 2 * V || result.radius.length !== V ||
		result.valid.length !== V) {
		throw new Error('result dimensions do not match the geometry');
	}

	let lines = [];

	// positions, in vertex order, preserving the original coordinates exactly
	for (let i = 0; i < V; i++) {
		let p = geometry.positions[mesh.vertices[i]];
		if (!p) throw new Error('missing position for vertex ' + i);
		lines.push('v ' + p.x + ' ' + p.y + ' ' + p.z);
	}

	// one distinct texture vertex per valid corner; invalid faces emit none
	let vtCount = 0;
	let faceLines = [];
	for (let f of mesh.faces) {
		let verts = [];
		for (let v of f.adjacentVertices()) verts.push(v.index);
		if (verts.length !== 3) {
			throw new Error('only triangle meshes are supported');
		}

		let faceValid = verts.every(i => result.valid[i] === 1);
		let posTokens = verts.map(i => i + 1); // 1-based

		if (!faceValid) {
			// no fabricated texture coordinates for an invalid corner
			faceLines.push('f ' + posTokens.join(' '));
			continue;
		}

		let vtTokens = [];
		for (let i of verts) {
			let u = 0.5 + result.xy[2 * i] / scale;
			let v = 0.5 + result.xy[2 * i + 1] / scale;
			if (!Number.isFinite(u) || !Number.isFinite(v)) {
				throw new Error('non-finite texture coordinate at vertex ' + i);
			}
			lines.push('vt ' + u + ' ' + v);
			vtCount++;
			vtTokens.push(vtCount);
		}
		faceLines.push('f ' +
			posTokens[0] + '/' + vtTokens[0] + ' ' +
			posTokens[1] + '/' + vtTokens[1] + ' ' +
			posTokens[2] + '/' + vtTokens[2]);
	}

	// keep all position lines first, then texture coords, then faces
	return lines.join('\n') + '\n' + faceLines.join('\n') + '\n';
}

module.exports = buildDecalOBJ;
