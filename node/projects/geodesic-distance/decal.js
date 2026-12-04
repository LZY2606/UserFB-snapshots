/**
 * Builds a wavefront OBJ with per-corner texture coordinates derived from a
 * vector-heat logarithmic map. Every textured corner gets its own `vt` entry so
 * texture seams are not collapsed by position welding.
 * @module Projects
 */

/**
 * Writes an OBJ string for `geometry` decorated with the log map in `result`.
 * @memberof module:Projects
 * @param {module:Core.Geometry} geometry The mesh geometry that produced `result`.
 * @param {Object} result The output of {@link module:Projects.VectorHeatLogMap#compute}.
 * @param {Float64Array} result.xy Length-2V log coordinates.
 * @param {Uint8Array} result.valid Length-V validity flags.
 * @param {number} scale Finite positive factor mapping log coordinates to UVs:
 * `uv = (0.5, 0.5) + xy / scale`.
 * @returns {string} OBJ text preserving every position and the face winding.
 * Faces containing any invalid corner are written with position indices only.
 */
function buildDecalOBJ(geometry, result, scale) {
	if (geometry === undefined || geometry === null || geometry.mesh === undefined) {
		throw new Error('buildDecalOBJ: a valid Geometry is required');
	}
	if (result === undefined || result === null ||
		!(result.xy instanceof Float64Array) || !(result.valid instanceof Uint8Array)) {
		throw new Error('buildDecalOBJ: result must contain xy (Float64Array) and valid (Uint8Array)');
	}
	if (typeof scale !== 'number' || !Number.isFinite(scale) || scale <= 0) {
		throw new Error('buildDecalOBJ: scale must be a finite positive number');
	}

	let mesh = geometry.mesh;
	let V = mesh.vertices.length;
	if (result.xy.length !== 2 * V || result.valid.length !== V) {
		throw new Error('buildDecalOBJ: result dimensions do not match the geometry');
	}

	let lines = [];

	// Positions in vertex-index order, preserving the input coordinates exactly.
	for (let i = 0; i < V; i++) {
		let p = geometry.positions[mesh.vertices[i]];
		if (!p || !p.isValid()) throw new Error('buildDecalOBJ: non-finite vertex position');
		lines.push('v ' + p.x + ' ' + p.y + ' ' + p.z);
	}

	let texCoordCount = 0;
	for (let face of mesh.faces) {
		let corners = [...face.adjacentVertices()].map(v => v.index);
		if (corners.length !== 3) throw new Error('buildDecalOBJ: only triangle meshes are supported');

		let fullyValid = true;
		for (let vertexIndex of corners) {
			if (!result.valid[vertexIndex]) {
				fullyValid = false;
				break;
			}
		}

		if (!fullyValid) {
			// No texture coordinates are invented for a face touching an invalid corner.
			lines.push('f ' + (corners[0] + 1) + ' ' + (corners[1] + 1) + ' ' + (corners[2] + 1));
			continue;
		}

		// Each corner owns a distinct vt, keeping seams independent of welding.
		let vtIndices = [];
		for (let vertexIndex of corners) {
			let u = 0.5 + result.xy[2 * vertexIndex] / scale;
			let vCoord = 0.5 + result.xy[2 * vertexIndex + 1] / scale;
			if (!Number.isFinite(u) || !Number.isFinite(vCoord)) {
				throw new Error('buildDecalOBJ: valid corner produced non-finite texture coordinates');
			}
			lines.push('vt ' + u + ' ' + vCoord);
			texCoordCount++;
			vtIndices.push(texCoordCount);
		}

		lines.push('f ' +
			(corners[0] + 1) + '/' + vtIndices[0] + ' ' +
			(corners[1] + 1) + '/' + vtIndices[1] + ' ' +
			(corners[2] + 1) + '/' + vtIndices[2]);
	}

	return lines.join('\n') + '\n';
}

module.exports = buildDecalOBJ;
