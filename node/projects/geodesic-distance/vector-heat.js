let Module = require('../../linear-algebra/linear-algebra-asm.js');

/**
 * @classdesc Implements the vector heat method of Sharp, Solaiman and Crane
 * (https://www.cs.cmu.edu/~kmcrane/Projects/VectorHeatMethod/) on top of the
 * halfedge mesh data structure. A genuine Levi-Civita connection Laplacian
 * (unit-modulus parallel transport coefficients, never the real cotan
 * coefficients of Geometry.complexLaplaceMatrix) is factored once at
 * construction time and reused for every log-map query.
 */
class VectorHeatLogMap {
	/**
	 * Builds the intrinsic tangent frames, the connection Laplacian and the
	 * short-time connection heat operator for the given geometry. The geometry
	 * is snapshotted: later mutation of the input mesh never affects this
	 * solver.
	 * @param {Object} geometry A core Geometry backed by a non-degenerate,
	 * consistently oriented 2-manifold triangle mesh (open boundaries allowed).
	 * @param {Object} [options]
	 * @param {number} [options.timeScale=1] Finite positive multiplier applied
	 * to the per-component squared mean edge length when choosing the heat time.
	 * @param {number[]} [options.frameOffsets] Per-vertex finite rotations (in
	 * radians) added to each intrinsic tangent frame. Defaults to all zeros.
	 */
	constructor(geometry, options = {}) {
		this._disposed = false;
		this._factorizations = 0;
		this._solves = 0;
		this._lastResult = null;
		this._handles = [];

		let snapshot = snapshotGeometry(geometry);
		this.V = snapshot.V;
		this.F = snapshot.F;
		this._positions = snapshot.positions;
		this._faceVerts = snapshot.faceVerts;
		this._normals = snapshot.normals;
		this._mass = snapshot.mass;
		this._comp = snapshot.comp;
		this._compTime = snapshot.compTime;
		this._edges = snapshot.edges;
		this._vStart = snapshot.vStart;
		this._vEdges = snapshot.vEdges;

		let timeScale = 1;
		if (options.timeScale !== undefined) {
			timeScale = options.timeScale;
		}
		if (typeof timeScale !== 'number' || !Number.isFinite(timeScale) || timeScale <= 0) {
			throw new Error('timeScale must be a finite positive number');
		}
		this._timeScale = timeScale;

		let offsets = new Float64Array(this.V);
		if (options.frameOffsets !== undefined && options.frameOffsets !== null) {
			let fo = options.frameOffsets;
			if (fo.length !== this.V) {
				throw new Error('frameOffsets must contain one finite angle per vertex');
			}
			for (let i = 0; i < this.V; i++) {
				let a = fo[i];
				if (typeof a !== 'number' || !Number.isFinite(a)) {
					throw new Error('frameOffsets must contain finite radians');
				}
				offsets[i] = a;
			}
		}
		this._frameOffsets = offsets;

		// intrinsic frame angle of every outgoing halfedge ray
		let rayAngle = buildFrames(geometry, snapshot, offsets);

		// parallel transport coefficients of every edge
		fillTransport(snapshot, rayAngle);

		this._buildOperators();
	}

	/**
	 * Computes the logarithmic map centered at sourceIndex. Only the right hand
	 * sides change between queries; the factorized operators are reused.
	 * @param {number} sourceIndex Index of the source vertex.
	 * @param {number} [sourceAngle=0] Finite radians; direction of the marker's
	 * positive horizontal axis inside the source tangent frame.
	 * @returns {{xy: Float64Array, radius: Float64Array, valid: Uint8Array}}
	 * Per-vertex log coordinates (length 2V interleaved), heat-approx geodesic
	 * radius (length V) and validity flags (length V).
	 */
	compute(sourceIndex, sourceAngle = 0) {
		if (this._disposed) throw new Error('solver has been disposed');
		if (!Number.isInteger(sourceIndex) || sourceIndex < 0 || sourceIndex >= this.V) {
			throw new Error('sourceIndex must be an integer vertex index');
		}
		if (typeof sourceAngle !== 'number' || !Number.isFinite(sourceAngle)) {
			throw new Error('sourceAngle must be a finite number');
		}

		let V = this.V;
		let edges = this._edges;
		let vStart = this._vStart;
		let vEdges = this._vEdges;
		let positions = this._positions;
		let comp = this._comp;
		let sourceComp = comp[sourceIndex];

		// ---- right hand sides -------------------------------------------------
		// radial one-ring: face-angle weighted unit directions (VHM Sec. 4.2);
		// horizontal source: unit lumped vector delta carrying sourceAngle.
		let radRe = new Float64Array(V);
		let radIm = new Float64Array(V);
		let horRe = new Float64Array(V);
		let horIm = new Float64Array(V);
		horRe[sourceIndex] = Math.cos(sourceAngle);
		horIm[sourceIndex] = Math.sin(sourceAngle);

		let faces = this._faceVerts;
		for (let f = 0; f < this.F; f++) {
			let tri = [faces[3 * f], faces[3 * f + 1], faces[3 * f + 2]];
			for (let k = 0; k < 3; k++) {
				if (tri[k] !== sourceIndex) continue;
				// corner angle of this face at the source
				let theta = cornerAngle(this._positions, tri[k], tri[(k + 1) % 3], tri[(k + 2) % 3]);
				let w = 0.5 * theta;
				for (let m = 1; m < 3; m++) {
					let j = tri[(k + m) % 3];
					// unit direction source -> j, expressed in the frame of j.
					// The reversed ray j -> source has frame angle beta (or
					// alpha when the edge is stored the other way), so the
					// outward source -> j direction is that angle minus pi.
					let edgeId = this._findEdge(vStart, vEdges, sourceIndex, j);
					let e = edges[edgeId];
					let reverseAngle = e.i === sourceIndex ? e.beta : e.alpha;
					let dirAngle = reverseAngle - Math.PI;
					radRe[j] += w * Math.cos(dirAngle);
					radIm[j] += w * Math.sin(dirAngle);
				}
			}
		}

		let bRad = new Module.ComplexDenseMatrix(V, 1);
		let bHor = new Module.ComplexDenseMatrix(V, 1);
		this._handles.push(bRad, bHor);
		for (let i = 0; i < V; i++) {
			let zr = new Module.Complex(radRe[i], radIm[i]);
			bRad.set(i, 0, zr);
			zr.delete();
			let zh = new Module.Complex(horRe[i], horIm[i]);
			bHor.set(i, 0, zh);
			zh.delete();
		}

		// ---- short time connection heat (same operator for both fields) ------
		let uRadHandle = this._facF.solvePositiveDefinite(bRad);
		let uHorHandle = this._facF.solvePositiveDefinite(bHor);
		this._solves += 2;
		this._handles.push(uRadHandle, uHorHandle);

		let uRadRe = new Float64Array(V);
		let uRadIm = new Float64Array(V);
		let uHorRe = new Float64Array(V);
		let uHorIm = new Float64Array(V);
		let compHMax = new Float64Array(this._compTime.length);
		let compRMax = new Float64Array(this._compTime.length);
		for (let i = 0; i < V; i++) {
			let zr = uRadHandle.get(i, 0);
			uRadRe[i] = Module.real(zr);
			uRadIm[i] = Module.imag(zr);
			zr.delete();
			let zh = uHorHandle.get(i, 0);
			uHorRe[i] = Module.real(zh);
			uHorIm[i] = Module.imag(zh);
			zh.delete();
			compRMax[comp[i]] = Math.max(compRMax[comp[i]],
				Math.hypot(uRadRe[i], uRadIm[i]));
			compHMax[comp[i]] = Math.max(compHMax[comp[i]],
				Math.hypot(uHorRe[i], uHorIm[i]));
		}
		bRad.delete();
		bHor.delete();
		uRadHandle.delete();
		uHorHandle.delete();
		this._handles.length -= 4;

		// the radial field only carries direction: normalize before integrating
		let nRadRe = new Float64Array(V);
		let nRadIm = new Float64Array(V);
		for (let i = 0; i < V; i++) {
			let n = Math.hypot(uRadRe[i], uRadIm[i]);
			if (n > 0) {
				nRadRe[i] = uRadRe[i] / n;
				nRadIm[i] = uRadIm[i] / n;
			}
		}

		// ---- integrated divergence of the radial field ----------------------
		// Lift each intrinsic tangent vector back into ambient 3D and apply the
		// same face cotan divergence used by the scalar heat method, so the
		// gradient and divergence remain exact discrete adjoints.
		let x3 = new Float64Array(3 * V);
		for (let i = 0; i < V; i++) {
			if (i === sourceIndex) continue;
			let theta = Math.atan2(nRadIm[i], nRadRe[i]);
			let vec = reconstructTangent(this._positions, this._normals, edges,
				vStart, vEdges, i, theta);
			x3[3 * i] = vec[0];
			x3[3 * i + 1] = vec[1];
			x3[3 * i + 2] = vec[2];
		}

		let divergence = new Float64Array(V);
		for (let f = 0; f < this.F; f++) {
			let a = faces[3 * f];
			let b = faces[3 * f + 1];
			let c = faces[3 * f + 2];
			let cot = cornerCotans(this._positions, a, b, c); // cot at a, b, c
			let xf = (x3[3 * a] + x3[3 * b] + x3[3 * c]) / 3;
			let yf = (x3[3 * a + 1] + x3[3 * b + 1] + x3[3 * c + 1]) / 3;
			let zf = (x3[3 * a + 2] + x3[3 * b + 2] + x3[3 * c + 2]) / 3;

			function edge(p, q) {
				return [
					positions[3 * q] - positions[3 * p],
					positions[3 * q + 1] - positions[3 * p + 1],
					positions[3 * q + 2] - positions[3 * p + 2]
				];
			}
			function dot(x, y, z, e) {
				return x * e[0] + y * e[1] + z * e[2];
			}

			// corner a: edges a->b (cotangent at c) and a->c (cotangent at b)
			if (a !== sourceIndex) {
				let eab = edge(a, b);
				let eac = edge(a, c);
				divergence[a] += 0.5 * (cot[2] * dot(xf, yf, zf, eab) +
					cot[1] * dot(xf, yf, zf, eac));
			}
			// corner b: edges b->a (cotangent at c) and b->c (cotangent at a)
			if (b !== sourceIndex) {
				let eba = edge(b, a);
				let ebc = edge(b, c);
				divergence[b] += 0.5 * (cot[2] * dot(xf, yf, zf, eba) +
					cot[0] * dot(xf, yf, zf, ebc));
			}
			// corner c: edges c->a (cotangent at b) and c->b (cotangent at a)
			if (c !== sourceIndex) {
				let eca = edge(c, a);
				let ecb = edge(c, b);
				divergence[c] += 0.5 * (cot[1] * dot(xf, yf, zf, eca) +
					cot[0] * dot(xf, yf, zf, ecb));
			}
		}

		// ---- scalar Poisson solve for the distance ---------------------------
		// The radial field has genuine nonzero total flux (its divergence sums
		// to the boundary flux), so the RHS is not zero-mean and must not be
		// projected as if it were. The 1e-8 diagonal shift makes L invertible;
		// the constant mode it introduces cancels exactly when the distance is
		// pinned to zero at the source.
		let dHandle = new Module.DenseMatrix(V, 1);
		this._handles.push(dHandle);
		for (let i = 0; i < V; i++) {
			dHandle.set(i, 0, -divergence[i]);
		}
		let phiHandle = this._facL.solvePositiveDefinite(dHandle);
		this._solves += 1;
		this._handles.push(phiHandle);
		let phi = new Float64Array(V);
		for (let i = 0; i < V; i++) phi[i] = phiHandle.get(i, 0);
		dHandle.delete();
		phiHandle.delete();
		this._handles.length -= 2;

		// pin the source distance to zero
		let phiSource = phi[sourceIndex];

		// ---- assemble log coordinates ----------------------------------------
		let xy = new Float64Array(2 * V);
		let radius = new Float64Array(V);
		let valid = new Uint8Array(V);
		// Reachability is decided first by the connected-component test. Within
		// the source component, a point whose two transported fields have decayed
		// to roundoff relative to that component's strongest field has no usable
		// phase and is rejected; any larger signal still defines a relative phase.
		// An unreachable component solves to an exact numerical zero, so it falls
		// below the component-relative floor automatically.
		let hTol = 1e-12 * compHMax[sourceComp];
		let rTol = 1e-12 * compRMax[sourceComp];

		for (let i = 0; i < V; i++) {
			radius[i] = Infinity;
			if (i === sourceIndex) {
				radius[i] = 0;
				valid[i] = 1;
				continue;
			}
			if (comp[i] !== sourceComp) continue; // unreachable component

			let hMag = Math.hypot(uHorRe[i], uHorIm[i]);
			let rMag = Math.hypot(uRadRe[i], uRadIm[i]);
			let r = phi[i] - phiSource;
			if (!(hMag >= hTol) || !(rMag >= rTol) ||
				!Number.isFinite(r) || r < -1e-9) {
				continue; // phase undefined / degenerate point
			}
			if (r < 0) r = 0;

			// relative phase between the two transported fields:
			// arg(u_rad * conj(u_hor)), never the bare local frame phase
			let zRe = uRadRe[i] * uHorRe[i] + uRadIm[i] * uHorIm[i];
			let zIm = uRadIm[i] * uHorRe[i] - uRadRe[i] * uHorIm[i];
			let theta = Math.atan2(zIm, zRe);

			let x = r * Math.cos(theta);
			let y = r * Math.sin(theta);
			if (!Number.isFinite(x) || !Number.isFinite(y)) continue;

			xy[2 * i] = x;
			xy[2 * i + 1] = y;
			radius[i] = r;
			valid[i] = 1;
		}

		let result = {xy, radius, valid};
		this._lastResult = result;
		return result;
	}

	/**
	 * Returns cumulative solver statistics since construction.
	 * @returns {{factorizations: number, solves: number}}
	 */
	stats() {
		return {factorizations: this._factorizations, solves: this._solves};
	}

	/**
	 * Releases every emscripten heap object owned by this solver. The bundled
	 * embind bindings give factorization handles no working destructor, so the
	 * two factorizations live until process exit; no global memory manager call
	 * is made and other solvers are never touched. Queries after disposal
	 * throw.
	 */
	dispose() {
		if (this._disposed) return;
		for (let h of this._handles) {
			h.delete();
		}
		this._handles.length = 0;
		if (this._matF) { this._matF.delete(); this._matF = null; }
		if (this._matL) { this._matL.delete(); this._matL = null; }
		this._facF = null;
		this._facL = null;
		this._disposed = true;
	}

	_findEdge(vStart, vEdges, i, j) {
		for (let k = vStart[i]; k < vStart[i + 1]; k++) {
			let e = this._edges[vEdges[k]];
			if ((e.i === i && e.j === j) || (e.j === i && e.i === j)) return vEdges[k];
		}
		throw new Error('internal error: edge not found in one-ring');
	}

	_buildOperators() {
		let V = this.V;
		let edges = this._edges;
		let mass = this._mass;
		let comp = this._comp;
		let time = this._compTime;

		// complex connection heat operator F = M + t L^C and real Poisson L
		let cTrip = new Module.ComplexTriplet(V, V);
		let rTrip = new Module.Triplet(V, V);
		this._handles.push(cTrip, rTrip);
		for (let i = 0; i < V; i++) {
			let c0 = new Module.Complex(mass[i] + time[comp[i]] * this._timeScale * 1e-8, 0);
			cTrip.addEntry(i, i, c0);
			c0.delete();
			rTrip.addEntry(i, i, 1e-8);
		}
		for (let e of edges) {
			let w = e.weight;
			let t = time[comp[e.i]] * this._timeScale;

			// real cotan Laplacian (positive definite convention)
			rTrip.addEntry(e.i, e.i, w);
			rTrip.addEntry(e.j, e.j, w);
			rTrip.addEntry(e.i, e.j, -w);
			rTrip.addEntry(e.j, e.i, -w);

			// Hermitian connection coefficients. rho_ij transports frame i to
			// frame j, so the (i, j) entry uses the reverse transport j -> i,
			// which is conj(rho_ij): L^C_ij = -w * conj(rho_ij)
			let re = -w * e.rhoRe;
			let im = w * e.rhoIm;
			let cij = new Module.Complex(t * re, t * im);
			cTrip.addEntry(e.i, e.j, cij);
			cij.delete();
			let cji = new Module.Complex(t * re, -t * im); // -w * rho_ij
			cTrip.addEntry(e.j, e.i, cji);
			cji.delete();
			let di = new Module.Complex(t * w, 0);
			cTrip.addEntry(e.i, e.i, di);
			di.delete();
			let dj = new Module.Complex(t * w, 0);
			cTrip.addEntry(e.j, e.j, dj);
			dj.delete();
		}

		let matF = new Module.ComplexSparseMatrix(cTrip);
		let matL = new Module.SparseMatrix(rTrip);
		cTrip.delete();
		rTrip.delete();
		this._handles.length -= 2;
		this._matF = matF;
		this._matL = matL;

		// one factorization per operator, reused for every query
		this._facF = matF.chol();
		this._facL = matL.chol();
		this._factorizations += 2;
	}
}

/**
 * Edge record with cotan weight, intrinsic frame angles of both directed rays
 * and the parallel transport coefficient i -> j.
 */
class EdgeRecord {
	constructor(i, j, length, hi, hj) {
		this.i = i;
		this.j = j;
		this.length = length;
		// halfedge indices of the directed rays i -> j and j -> i
		this.hi = hi;
		this.hj = hj;
		// cotan of the angle opposite each directed halfedge (0 on a
		// boundary side); the Laplacian weight is their average
		this.cotHi = 0;
		this.cotHj = 0;
		// frame angle of ray i -> j in frame i and ray j -> i in frame j
		this.alpha = 0;
		this.beta = 0;
		this.rhoRe = 1;
		this.rhoIm = 0;
	}

	get weight() {
		return 0.5 * (this.cotHi + this.cotHj);
	}
}

/**
 * Validates the input and snapshots all geometry into plain typed arrays, so
 * the solver never depends on later external mutation.
 */
function snapshotGeometry(geometry) {
	if (!geometry || !geometry.mesh || !Array.isArray(geometry.mesh.vertices)) {
		throw new Error('first argument must be a core Geometry');
	}
	let mesh = geometry.mesh;
	let V = mesh.vertices.length;
	let F = mesh.faces.length;
	if (V < 3 || F < 1) {
		throw new Error('geometry must contain a triangle mesh');
	}
	let positions = new Float64Array(3 * V);
	for (let i = 0; i < V; i++) {
		let p = geometry.positions[mesh.vertices[i]];
		if (!p || [p.x, p.y, p.z].some(x => typeof x !== 'number' || !Number.isFinite(x))) {
			throw new Error('all vertex positions must be finite');
		}
		positions[3 * i] = p.x;
		positions[3 * i + 1] = p.y;
		positions[3 * i + 2] = p.z;
	}

	let faceVerts = new Uint32Array(3 * F);
	let faceAreas = new Float64Array(F);
	for (let f = 0; f < F; f++) {
		let verts = [];
		for (let v of mesh.faces[f].adjacentVertices()) verts.push(v.index);
		if (verts.length !== 3 || new Set(verts).size !== 3) {
			throw new Error('only non-degenerate triangle meshes are supported');
		}
		faceVerts[3 * f] = verts[0];
		faceVerts[3 * f + 1] = verts[1];
		faceVerts[3 * f + 2] = verts[2];
		let area = triangleArea(positions, verts[0], verts[1], verts[2]);
		if (!(area > 0)) {
			throw new Error('mesh contains a degenerate face');
		}
		faceAreas[f] = area;
	}

	// barycentric dual area
	let mass = new Float64Array(V);
	for (let f = 0; f < F; f++) {
		let third = faceAreas[f] / 3;
		mass[faceVerts[3 * f]] += third;
		mass[faceVerts[3 * f + 1]] += third;
		mass[faceVerts[3 * f + 2]] += third;
	}
	for (let i = 0; i < V; i++) {
		if (!(mass[i] > 0)) throw new Error('mesh contains an unsupported vertex');
	}

	// area-weighted vertex normals, used to lift each intrinsic tangent vector
	// back into ambient 3D for the face-based integrated divergence
	let normals = new Float64Array(3 * V);
	for (let f = 0; f < F; f++) {
		let a = faceVerts[3 * f];
		let b = faceVerts[3 * f + 1];
		let c = faceVerts[3 * f + 2];
		let ux = positions[3 * b] - positions[3 * a];
		let uy = positions[3 * b + 1] - positions[3 * a + 1];
		let uz = positions[3 * b + 2] - positions[3 * a + 2];
		let vx = positions[3 * c] - positions[3 * a];
		let vy = positions[3 * c + 1] - positions[3 * a + 1];
		let vz = positions[3 * c + 2] - positions[3 * a + 2];
		let nx = uy * vz - uz * vy;
		let ny = uz * vx - ux * vz;
		let nz = ux * vy - uy * vx;
		for (let v of [a, b, c]) {
			normals[3 * v] += nx;
			normals[3 * v + 1] += ny;
			normals[3 * v + 2] += nz;
		}
	}
	for (let i = 0; i < V; i++) {
		let m = Math.hypot(normals[3 * i], normals[3 * i + 1], normals[3 * i + 2]);
		if (!(m > 0)) throw new Error('mesh contains an unsupported vertex normal');
		normals[3 * i] /= m;
		normals[3 * i + 1] /= m;
		normals[3 * i + 2] /= m;
	}

	// edges from halfedges, with geometric weights and orientation checks
	let edgeKey = new Map();
	let edges = [];
	let halfedgeEdge = new Map();
	for (let h of mesh.halfedges) {
		if (h.onBoundary) continue;
		let i = h.vertex.index;
		let j = h.twin.vertex.index;
		if (i === j) throw new Error('mesh contains a zero-length edge');
		let key = i < j ? i + ':' + j : j + ':' + i;
		if (edgeKey.has(key)) {
			if (!h.twin.onBoundary) {
				// two incident faces must be distinct and traverse the edge in
				// opposite directions, i.e. orientation is consistent
				let thirdA = thirdVertex(mesh, h);
				let thirdB = thirdVertex(mesh, h.twin);
				if (thirdA === thirdB || thirdA < 0 || thirdB < 0) {
					throw new Error('mesh is not an oriented 2-manifold');
				}
			}
		} else {
			let lo = Math.min(i, j);
			let hi2 = Math.max(i, j);
			let len = edgeLength(positions, lo, hi2);
			if (!(len > 0)) throw new Error('mesh contains a zero-length edge');
			// h runs i -> j; keep the halfedge index for each directed ray,
			// using the (possibly boundary) twin for the reverse direction
			let forward = i === lo ? h.index : h.twin.index;
			let backward = i === lo ? h.twin.index : h.index;
			let rec = new EdgeRecord(lo, hi2, len, forward, backward);
			edgeKey.set(key, edges.length);
			edges.push(rec);
		}
		halfedgeEdge.set(h, edgeKey.get(key));
	}

	// per-directed cotan weights; a boundary halfedge contributes zero
	for (let h of mesh.halfedges) {
		if (h.onBoundary) continue;
		let rec = edges[halfedgeEdge.get(h)];
		let cot = cotanHalfedge(positions, h);
		if (h.vertex.index === rec.i) rec.cotHi += cot;
		else rec.cotHj += cot;
	}

	// CSR vertex -> edge adjacency
	let degree = new Uint32Array(V);
	for (let e of edges) { degree[e.i]++; degree[e.j]++; }
	let vStart = new Uint32Array(V + 1);
	for (let i = 0; i < V; i++) vStart[i + 1] = vStart[i] + degree[i];
	let vEdges = new Uint32Array(vStart[V]);
	let cursor = Uint32Array.from(vStart.subarray(0, V));
	edges.forEach((e, id) => {
		vEdges[cursor[e.i]++] = id;
		vEdges[cursor[e.j]++] = id;
	});

	// connected components
	let comp = new Int32Array(V).fill(-1);
	let compCount = 0;
	let queue = [];
	for (let seed = 0; seed < V; seed++) {
		if (comp[seed] !== -1) continue;
		comp[seed] = compCount;
		queue.length = 0;
		queue.push(seed);
		let qHead = 0;
		while (qHead < queue.length) {
			let i = queue[qHead++];
			for (let k = vStart[i]; k < vStart[i + 1]; k++) {
				let e = edges[vEdges[k]];
				let j = e.i === i ? e.j : e.i;
				if (comp[j] === -1) {
					comp[j] = compCount;
					queue.push(j);
				}
			}
		}
		compCount++;
	}

	// per-component heat time = mean edge length squared
	let compLenSum = new Float64Array(compCount);
	let compEdgeCount = new Float64Array(compCount);
	for (let e of edges) {
		let c = comp[e.i];
		compLenSum[c] += e.length;
		compEdgeCount[c] += 1;
	}
	let compTime = new Float64Array(compCount);
	for (let c = 0; c < compCount; c++) {
		let mean = compLenSum[c] / compEdgeCount[c];
		compTime[c] = mean * mean;
	}

	// sorted-vertex key of every real face, used to tell whether two adjacent
	// rays around a vertex actually bound a face (relevant at boundaries)
	let faceKeys = new Set();
	for (let f = 0; f < F; f++) {
		let tri = [faceVerts[3 * f], faceVerts[3 * f + 1], faceVerts[3 * f + 2]].sort((a, b) => a - b);
		faceKeys.add(tri[0] + ':' + tri[1] + ':' + tri[2]);
	}

	return {
		V, F, positions, faceVerts, faceKeys, normals, mass, edges, vStart, vEdges, comp, compTime
	};
}

/**
 * Lays out every one-ring in an intrinsic tangent frame: the ray toward the
 * smallest indexed neighbor is the reference ray, rays advance with face
 * winding, the total interior angle unfolds to 2 pi (interior) or pi
 * (boundary), and the per-vertex frameOffsets rotation is applied last.
 * Returns frame angles indexed by halfedge index.
 */
function buildFrames(geometry, snapshot, offsets) {
	let mesh = geometry.mesh;
	let rayAngle = new Float64Array(mesh.halfedges.length);

	for (let v of mesh.vertices) {
		let vi = v.index;
		// the connectivity "CCW" walk (twin.next) is geometrically clockwise for
		// CCW wound faces, so the reverse walk lays the rays out counterclockwise
		let rays = [];
		for (let h of v.adjacentHalfedges(false)) rays.push(h);

		// reference ray: smallest neighbor index
		let ref = 0;
		for (let k = 1; k < rays.length; k++) {
			if (rays[k].twin.vertex.index < rays[ref].twin.vertex.index) ref = k;
		}

		// cumulative face angles between consecutive CCW rays, measured directly
		// from positions so the wedge always follows the walk rather than the
		// fixed face owned by a halfedge; the exterior gap at a boundary vertex
		// has no face and contributes nothing
		let totalAngle = 0;
		let raw = new Float64Array(rays.length);
		for (let k = 0; k < rays.length; k++) {
			let h = rays[(ref + k) % rays.length];
			let nextH = rays[(ref + k + 1) % rays.length];
			let a = h.twin.vertex.index;
			let b = nextH.twin.vertex.index;
			raw[k] = totalAngle;
			let tri = [vi, a, b].sort((p, q) => p - q);
			if (snapshot.faceKeys.has(tri[0] + ':' + tri[1] + ':' + tri[2])) {
				totalAngle += cornerAngle(snapshot.positions, vi, a, b);
			}
		}
		if (!(totalAngle > 0)) throw new Error('degenerate tangent fan at vertex ' + vi);
		let target = v.onBoundary() ? Math.PI : 2 * Math.PI;
		let scale = target / totalAngle;
		// frameOffsets[vi] rotates the frame *basis* by +phi, so the intrinsic
		// coordinate (ray angle) of every fixed geometric vector rotates by the
		// inverse amount -phi
		let phi = offsets[vi];

		for (let k = 0; k < rays.length; k++) {
			let h = rays[(ref + k) % rays.length];
			rayAngle[h.index] = raw[k] * scale - phi;
		}
	}

	return rayAngle;
}

/**
 * Fills alpha/beta frame angles and the unit parallel transport coefficient
 * rho_ij for every edge. The ray i->j has frame angle alpha and the reversed
 * ray j->i has frame angle beta; a vector pointing along i->j therefore has
 * frame-j angle beta - pi, so transporting frame i into frame j rotates by
 * gamma = (beta - pi) - alpha.
 */
function fillTransport(snapshot, rayAngle) {
	for (let e of snapshot.edges) {
		e.alpha = rayAngle[e.hi]; // ray i -> j in frame i
		e.beta = rayAngle[e.hj]; // ray j -> i in frame j
		let gamma = e.beta - Math.PI - e.alpha;
		e.rhoRe = Math.cos(gamma);
		e.rhoIm = Math.sin(gamma);
	}
}

function thirdVertex(mesh, h) {
	// distinct vertex of h.face not on the edge h / h.twin
	let a = h.vertex.index;
	let b = h.twin.vertex.index;
	for (let v of h.face.adjacentVertices()) {
		let idx = v.index;
		if (idx !== a && idx !== b) return idx;
	}
	return -1;
}

function edgeLength(positions, i, j) {
	let dx = positions[3 * j] - positions[3 * i];
	let dy = positions[3 * j + 1] - positions[3 * i + 1];
	let dz = positions[3 * j + 2] - positions[3 * i + 2];
	return Math.hypot(dx, dy, dz);
}

function triangleArea(positions, a, b, c) {
	let ux = positions[3 * b] - positions[3 * a];
	let uy = positions[3 * b + 1] - positions[3 * a + 1];
	let uz = positions[3 * b + 2] - positions[3 * a + 2];
	let vx = positions[3 * c] - positions[3 * a];
	let vy = positions[3 * c + 1] - positions[3 * a + 1];
	let vz = positions[3 * c + 2] - positions[3 * a + 2];
	let cx = uy * vz - uz * vy;
	let cy = uz * vx - ux * vz;
	let cz = ux * vy - uy * vx;
	return 0.5 * Math.hypot(cx, cy, cz);
}

function cornerAngle(positions, v, a, b) {
	let ux = positions[3 * a] - positions[3 * v];
	let uy = positions[3 * a + 1] - positions[3 * v + 1];
	let uz = positions[3 * a + 2] - positions[3 * v + 2];
	let vx = positions[3 * b] - positions[3 * v];
	let vy = positions[3 * b + 1] - positions[3 * v + 1];
	let vz = positions[3 * b + 2] - positions[3 * v + 2];
	let nu = Math.hypot(ux, uy, uz);
	let nv = Math.hypot(vx, vy, vz);
	let cos = (ux * vx + uy * vy + uz * vz) / (nu * nv);
	return Math.acos(Math.max(-1, Math.min(1, cos)));
}

/**
 * Lifts an intrinsic 2D tangent vector (angle theta in vertex i's frame) into
 * ambient 3D. The frame's real axis is identified with the tangent projection
 * of the first incident edge's world direction; rotating by theta minus that
 * ray's intrinsic angle reconstructs the transported vector.
 */
function reconstructTangent(positions, normals, edges, vStart, vEdges, i, theta) {
	let edgeId = vEdges[vStart[i]];
	let e = edges[edgeId];
	let j = e.i === i ? e.j : e.i;
	let alpha = e.i === i ? e.alpha : e.beta;

	let dx = positions[3 * j] - positions[3 * i];
	let dy = positions[3 * j + 1] - positions[3 * i + 1];
	let dz = positions[3 * j + 2] - positions[3 * i + 2];
	let nx = normals[3 * i];
	let ny = normals[3 * i + 1];
	let nz = normals[3 * i + 2];
	let d = dx * nx + dy * ny + dz * nz;
	dx -= d * nx; dy -= d * ny; dz -= d * nz;
	let dl = Math.hypot(dx, dy, dz);
	dx /= dl; dy /= dl; dz /= dl;

	// Rodrigues rotation by (theta - alpha) about the vertex normal
	let ang = theta - alpha;
	let ca = Math.cos(ang);
	let sa = Math.sin(ang);
	let dot = nx * dx + ny * dy + nz * dz;
	let rx = ca * dx + sa * (ny * dz - nz * dy) + (1 - ca) * nx * dot;
	let ry = ca * dy + sa * (nz * dx - nx * dz) + (1 - ca) * ny * dot;
	let rz = ca * dz + sa * (nx * dy - ny * dx) + (1 - ca) * nz * dot;
	return [rx, ry, rz];
}

/**
 * Cotangents of the three interior angles of triangle (a, b, c), returned in
 * that vertex order. Computed from positions so a face never borrows the
 * cotangent stored on the neighboring face across an edge.
 */
function cornerCotans(positions, a, b, c) {
	function vec(p, q) {
		return [
			positions[3 * q] - positions[3 * p],
			positions[3 * q + 1] - positions[3 * p + 1],
			positions[3 * q + 2] - positions[3 * p + 2]
		];
	}
	function cotAt(v, p, q) {
		let u = vec(v, p);
		let w = vec(v, q);
		let cx = u[1] * w[2] - u[2] * w[1];
		let cy = u[2] * w[0] - u[0] * w[2];
		let cz = u[0] * w[1] - u[1] * w[0];
		let cross = Math.hypot(cx, cy, cz);
		if (!(cross > 0)) return 0;
		return (u[0] * w[0] + u[1] * w[1] + u[2] * w[2]) / cross;
	}
	return [cotAt(a, b, c), cotAt(b, c, a), cotAt(c, a, b)];
}

/**
 * Cotangent of the angle opposite a non-boundary halfedge, matching
 * Geometry.cotan: u = vector(h.prev), v = -vector(h.next).
 */
function cotanHalfedge(positions, h) {
	if (h.onBoundary) return 0;
	let p0 = h.prev.vertex.index;
	let p1 = h.prev.next.vertex.index; // tip of h.prev == h.vertex
	let p2 = h.next.vertex.index;
	let p3 = h.next.next.vertex.index; // tip of h.next

	// u = vector(h.prev): p1 - p0
	let ux = positions[3 * p1] - positions[3 * p0];
	let uy = positions[3 * p1 + 1] - positions[3 * p0 + 1];
	let uz = positions[3 * p1 + 2] - positions[3 * p0 + 2];
	// v = -vector(h.next): p2 - p3
	let vx = positions[3 * p2] - positions[3 * p3];
	let vy = positions[3 * p2 + 1] - positions[3 * p3 + 1];
	let vz = positions[3 * p2 + 2] - positions[3 * p3 + 2];
	let cx = uy * vz - uz * vy;
	let cy = uz * vx - ux * vz;
	let cz = ux * vy - uy * vx;
	let cross = Math.hypot(cx, cy, cz);
	if (!(cross > 0)) return 0;
	return (ux * vx + uy * vy + uz * vz) / cross;
}

module.exports = VectorHeatLogMap;
