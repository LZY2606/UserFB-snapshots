let LinearAlgebra = require('../../linear-algebra/linear-algebra.js');
let memoryManager = LinearAlgebra.memoryManager;
let Vector = LinearAlgebra.Vector;
let Complex = LinearAlgebra.Complex;
let ComplexDenseMatrix = LinearAlgebra.ComplexDenseMatrix;
let ComplexSparseMatrix = LinearAlgebra.ComplexSparseMatrix;
let ComplexTriplet = LinearAlgebra.ComplexTriplet;
let DenseMatrix = LinearAlgebra.DenseMatrix;
let SparseMatrix = LinearAlgebra.SparseMatrix;
let Triplet = LinearAlgebra.Triplet;

/**
 * Removes already-freed emscripten handles from the global registry. This never
 * deletes live objects (including those owned by other solvers); it only drops
 * stale references to handles that were released explicitly.
 * @private
 */
function pruneRegistry() {
	let list = memoryManager.objectList;
	let kept = [];
	for (let object of list) {
		let data = object && object.data;
		if (data && typeof data.isDeleted === 'function' && data.isDeleted()) continue;
		kept.push(object);
	}
	memoryManager.objectList = kept;
}

/**
 * This class implements the vector heat method of Sharp, Crane et al.
 * (https://www.cs.cmu.edu/~kmcrane/Projects/VectorHeatMethod/) to compute an
 * intrinsic logarithmic map (polar geodesic coordinates) on a triangle mesh.
 *
 * Tangent vectors are represented as complex numbers in per-vertex intrinsic
 * tangent charts. Parallel transport between adjacent charts is encoded by a
 * genuine connection (complex) Laplacian - the real cotan weights of
 * {@link module:Core.Geometry#complexLaplaceMatrix} alone do NOT give a connection.
 *
 * A short-time connection heat operator is applied to two source fields: a
 * radial field whose source-ring initial value is built from face angles (so it
 * is unbiased on non-uniform triangle fans) and a unit horizontal field. The
 * integrated radial field gives geodesic distance while the relative phase of
 * the two fields gives the bearing in the source chart.
 */
class VectorHeatLogMap {
	/**
	 * Builds every mesh-dependent operator once. Subsequent calls to
	 * {@link module:Projects.VectorHeatLogMap#compute} only swap right hand sides,
	 * so the sparse factorizations are reused.
	 * @constructor module:Projects.VectorHeatLogMap
	 * @param {module:Core.Geometry} geometry The geometry of a non-degenerate,
	 * consistently oriented, manifold triangle mesh (open boundaries allowed).
	 * @param {Object} [options]
	 * @param {number} [options.timeScale=1] Positive finite multiplier applied to
	 * the per-component heat time t = meanEdgeLength^2 * timeScale.
	 * @param {number[]} [options.frameOffsets] Finite rotation (radians) of every
	 * vertex intrinsic chart, indexed by vertex number. Zero by default.
	 */
	constructor(geometry, options = {}) {
		if (geometry === undefined || geometry === null || geometry.mesh === undefined) {
			throw new Error('VectorHeatLogMap: a valid Geometry is required');
		}
		let mesh = geometry.mesh;
		if (!mesh.vertices || mesh.vertices.length < 3 || !mesh.faces || mesh.faces.length === 0) {
			throw new Error('VectorHeatLogMap: mesh must contain vertices and faces');
		}

		let timeScale = options.timeScale === undefined ? 1 : options.timeScale;
		if (typeof timeScale !== 'number' || !Number.isFinite(timeScale) || timeScale <= 0) {
			throw new Error('VectorHeatLogMap: timeScale must be a finite positive number');
		}

		let V = mesh.vertices.length;
		let frameOffsets = options.frameOffsets === undefined ? null : options.frameOffsets;
		if (frameOffsets !== null) {
			if (!Array.isArray(frameOffsets) && !(frameOffsets instanceof Float64Array) &&
				!(frameOffsets instanceof Float32Array)) {
				throw new Error('VectorHeatLogMap: frameOffsets must be an array of finite radians');
			}
			if (frameOffsets.length !== V) {
				throw new Error('VectorHeatLogMap: frameOffsets length must equal the vertex count');
			}
			for (let k = 0; k < V; k++) {
				if (typeof frameOffsets[k] !== 'number' || !Number.isFinite(frameOffsets[k])) {
					throw new Error('VectorHeatLogMap: frameOffsets must contain finite radians');
				}
			}
		}

		this._disposed = false;
		this._owned = []; // long-lived emscripten handles owned by this solver
		this._factorizations = 0;
		this._solves = 0;

		// --- geometry snapshot: indexed positions, never mutating the input ---
		let positions = new Array(V);
		for (let v of mesh.vertices) {
			let p = geometry.positions[v];
			if (!p || !p.isValid()) throw new Error('VectorHeatLogMap: non-finite vertex position');
			positions[v.index] = new Vector(p.x, p.y, p.z);
		}
		this._positions = positions;

		this._buildCharts(geometry, mesh, frameOffsets);
		this._buildOperators(geometry, mesh, timeScale);
		pruneRegistry();
	}

	/**
	 * Builds per-vertex intrinsic charts: CCW neighbor order, the intrinsic
	 * angle beta of every outgoing edge, the 3D orthonormal tangent frame
	 * (e1, e2) realizing the chart, and cotan edge weights / dual areas.
	 * @private
	 */
	_buildCharts(geometry, mesh, frameOffsets) {
		let V = mesh.vertices.length;
		let neigh = Array.from({ length: V }, () => []);
		let beta = Array.from({ length: V }, () => []);
		let e1 = new Array(V), e2 = new Array(V);
		let positions = this._positions;

		for (let v of mesh.vertices) {
			let i = v.index;

			// Outgoing halfedges in geometrically counter-clockwise order, i.e.
			// following the face winding. In this halfedge library prev.twin is
			// the CCW successor (twin.next walks clockwise).
			let ring = [];
			let h = v.halfedge;
			do {
				ring.push(h);
				h = h.prev.twin;
			} while (h !== v.halfedge);

			// Sum of incident face angles. A boundary vertex fans over pi, an
			// interior vertex over 2*pi.
			let angleSum = 0;
			for (let hh of ring) {
				if (!hh.onBoundary) angleSum += geometry.angle(hh.next.corner);
			}
			let gap = v.onBoundary() ? Math.PI - angleSum : 0;

			// Reference ray: the edge toward the smallest-indexed neighbor.
			let ref = 0;
			for (let k = 1; k < ring.length; k++) {
				if (ring[k].twin.vertex.index < ring[ref].twin.vertex.index) ref = k;
			}

			let angles = new Array(ring.length);
			angles[ref] = 0;
			for (let q = 1; q < ring.length; q++) {
				let prev = (ref + q - 1 + ring.length) % ring.length;
				let cur = (ref + q) % ring.length;
				let hk = ring[prev];
				let step = hk.onBoundary ? gap : geometry.angle(hk.next.corner);
				angles[cur] = angles[prev] + step;
			}

			for (let k = 0; k < ring.length; k++) {
				neigh[i].push(ring[k].twin.vertex.index);
				beta[i].push(angles[k]);
			}

			// 3D frame whose first axis points along the reference ray.
			let normal = geometry.vertexNormalAreaWeighted(v);
			let refVertex = ring[ref].twin.vertex;
			let axis = positions[refVertex.index].minus(positions[i]);
			axis = axis.minus(normal.times(axis.dot(normal)));
			if (axis.norm() === 0) throw new Error('VectorHeatLogMap: degenerate zero-length edge');
			axis.normalize();
			e1[i] = axis;
			e2[i] = normal.cross(axis).unit();
		}

		// Apply chart rotations. Rotating a frame physically by +phi makes every
		// vector's coordinate in that frame rotate by -phi, so the intrinsic edge
		// angles shift by -phi; the realized 3D frame rotates by +phi. Keeping the
		// two in sync leaves parallel transport angles (differences of betas)
		// unchanged, which is the expected gauge covariance.
		if (frameOffsets) {
			for (let i = 0; i < V; i++) {
				let phi = frameOffsets[i];
				let c = Math.cos(phi), s = Math.sin(phi);
				let old1 = e1[i], old2 = e2[i];
				e1[i] = old1.times(c).plus(old2.times(s));
				e2[i] = old1.times(-s).plus(old2.times(c));
				for (let k = 0; k < beta[i].length; k++) beta[i][k] -= phi;
			}
		}

		// Cotan weight per directed neighbor pair (symmetric). A weight can be
		// zero (e.g. an edge opposite a right angle) or negative (obtuse face);
		// only a non-finite value signals a degenerate mesh.
		let weight = new Map();
		for (let e of mesh.edges) {
			let h = e.halfedge;
			let a = h.vertex.index, b = h.twin.vertex.index;
			let w = (geometry.cotan(h) + geometry.cotan(h.twin)) / 2;
			if (!Number.isFinite(w)) {
				throw new Error('VectorHeatLogMap: non-finite cotan weight (degenerate face?)');
			}
			weight.set(a * V + b, w);
			weight.set(b * V + a, w);
		}

		let area = new Float64Array(V);
		for (let v of mesh.vertices) area[v.index] = geometry.barycentricDualArea(v);

		this._mesh = mesh;
		this._neigh = neigh;
		this._beta = beta;
		this._e1 = e1;
		this._e2 = e2;
		this._weight = weight;
		this._area = area;
	}

	/**
	 * Builds connected components, per-component heat times and the two sparse
	 * operators that are factorized once: the short-time connection heat
	 * operator F = M + t L_c (complex) and the scalar cotan Laplacian L used for
	 * the distance Poisson solve.
	 * @private
	 */
	_buildOperators(geometry, mesh, timeScale) {
		let V = mesh.vertices.length;
		let neigh = this._neigh, beta = this._beta, weight = this._weight, area = this._area;

		// Connected components via breadth-first search on the vertex graph.
		let component = new Int32Array(V).fill(-1);
		let components = [];
		for (let seed = 0; seed < V; seed++) {
			if (component[seed] !== -1) continue;
			let id = components.length;
			let members = [];
			let queue = [seed];
			component[seed] = id;
			while (queue.length) {
				let i = queue.pop();
				members.push(i);
				for (let j of neigh[i]) {
					if (component[j] === -1) {
						component[j] = id;
						queue.push(j);
					}
				}
			}
			components.push(members);
		}

		// Per-component heat time = mean squared edge length * timeScale.
		let heatTime = new Float64Array(components.length);
		for (let c = 0; c < components.length; c++) {
			let seen = new Set();
			let sumL2 = 0, count = 0;
			for (let i of components[c]) {
				for (let j of neigh[i]) {
					let key = i < j ? i * V + j : j * V + i;
					if (seen.has(key)) continue;
					seen.add(key);
					let p = this._positions[i], q = this._positions[j];
					sumL2 += p.minus(q).norm2();
					count++;
				}
			}
			heatTime[c] = (sumL2 / count) * timeScale;
			if (!Number.isFinite(heatTime[c]) || heatTime[c] <= 0) {
				throw new Error('VectorHeatLogMap: invalid heat time for component ' + c);
			}
		}

		// Parallel transport angle j -> i: a vector with chart angle alpha at j
		// has angle alpha + theta when expressed in chart i, where the shared
		// edge reads beta_i in chart i and beta_j in chart j.
		let transport = (i, j) => {
			let ki = neigh[i].indexOf(j);
			let kj = neigh[j].indexOf(i);
			return beta[j][kj] - beta[i][ki] - Math.PI;
		};

		let heatTriplet = new ComplexTriplet(V, V);
		let laplaceTriplet = new Triplet(V, V);
		for (let i = 0; i < V; i++) {
			let t = heatTime[component[i]];
			let sumWeight = 0;
			for (let k = 0; k < neigh[i].length; k++) {
				let j = neigh[i][k];
				let w = weight.get(i * V + j);
				sumWeight += w;

				// Connection Laplacian off-diagonal: -w * exp(-i theta), and the
				// heat operator multiplies that block by the heat time t.
				let theta = transport(i, j);
				let c = Math.cos(theta), s = Math.sin(theta);
				let z = new Complex(-t * w * c, t * w * s);
				heatTriplet.addEntry(z, i, j);
				z.delete();

				laplaceTriplet.addEntry(-w, i, j);
			}
			let heatDiag = new Complex(area[i] + t * sumWeight + 1e-8 * t, 0);
			heatTriplet.addEntry(heatDiag, i, i);
			heatDiag.delete();
			laplaceTriplet.addEntry(sumWeight + 1e-8, i, i);
		}
		pruneRegistry();

		let heatMatrix = ComplexSparseMatrix.fromTriplet(heatTriplet);
		heatTriplet.delete();
		let laplaceMatrix = SparseMatrix.fromTriplet(laplaceTriplet);
		laplaceTriplet.delete();
		pruneRegistry();

		this._component = component;
		this._components = components;
		this._heatTime = heatTime;
		this._transport = transport;
		this._heatMatrix = heatMatrix;
		this._laplaceMatrix = laplaceMatrix;
		this._owned.push(heatMatrix, laplaceMatrix);
		this._heatFactor = null;
		this._laplaceFactor = null;
	}

	/**
	 * Lazily factorizes both operators once. Factorizations are reused by every
	 * later query; only right hand sides change.
	 * @private
	 */
	_ensureFactors() {
		if (this._heatFactor === null) {
			this._heatFactor = this._heatMatrix.chol();
			this._factorizations++;
		}
		if (this._laplaceFactor === null) {
			this._laplaceFactor = this._laplaceMatrix.chol();
			this._factorizations++;
		}
	}

	/**
	 * Builds the radial source field initial value. On every face incident on
	 * the source vertex the two other corners receive a contribution along the
	 * source-to-neighbor edge weighted by half the cotangent of the opposite
	 * angle, which reproduces the intrinsic radial direction even when the
	 * triangle fan is non-uniform. Each contribution is first built in the source
	 * chart and then parallel transported into the neighbor's own chart, so the
	 * whole initial value transforms correctly under arbitrary chart rotations.
	 * The source entry (summed in the source chart) enforces zero total integral.
	 * @private
	 */
	_buildRadialRHS(sourceIndex) {
		let V = this._mesh.vertices.length;
		let neigh = this._neigh, beta = this._beta;
		let rhs = ComplexDenseMatrix.zeros(V, 1);
		let sourceVertex = this._mesh.vertices[sourceIndex];
		let sourceSum = new Complex(0, 0);

		for (let face of sourceVertex.adjacentFaces()) {
			let corners = [...face.adjacentCorners()];
			let angleAt = (vertexIndex) => {
				for (let corner of corners) {
					if (corner.vertex.index === vertexIndex) return this._angleOf(corner);
				}
				return undefined;
			};

			let verts = [...face.adjacentVertices()].map(v => v.index);
			let local = verts.indexOf(sourceIndex);
			let j = verts[(local + 1) % 3];
			let k = verts[(local + 2) % 3];

			let angleJ = angleAt(j);
			let angleK = angleAt(k);
			let lengthJ = this._positions[j].minus(this._positions[sourceIndex]).norm();
			let lengthK = this._positions[k].minus(this._positions[sourceIndex]).norm();

			let magnitudeJ = 0.5 * (1 / Math.tan(angleK)) * lengthJ;
			let magnitudeK = 0.5 * (1 / Math.tan(angleJ)) * lengthK;

			let chartJ = beta[sourceIndex][neigh[sourceIndex].indexOf(j)];
			let chartK = beta[sourceIndex][neigh[sourceIndex].indexOf(k)];

			// Source-chart contributions.
			let zJ = new Complex(Math.cos(chartJ) * magnitudeJ, Math.sin(chartJ) * magnitudeJ);
			let zK = new Complex(Math.cos(chartK) * magnitudeK, Math.sin(chartK) * magnitudeK);
			sourceSum = sourceSum.plus(zJ).plus(zK);

			// Transport into each neighbor's own chart: z_own = z_src * exp(i theta),
			// where theta is the connection angle from source to neighbor.
			let rotJ = new Complex(Math.cos(this._transport(sourceIndex, j)),
				Math.sin(this._transport(sourceIndex, j)));
			let rotK = new Complex(Math.cos(this._transport(sourceIndex, k)),
				Math.sin(this._transport(sourceIndex, k)));
			let ownJ = zJ.timesComplex(rotJ);
			let ownK = zK.timesComplex(rotK);
			rhs.set(rhs.get(j).plus(ownJ), j);
			rhs.set(rhs.get(k).plus(ownK), k);
			zJ.delete();
			zK.delete();
			rotJ.delete();
			rotK.delete();
			ownJ.delete();
			ownK.delete();
		}

		rhs.set(sourceSum.timesReal(-1), sourceIndex);
		sourceSum.delete();
		pruneRegistry();
		return rhs;
	}

	/**
	 * Face corner angle in radians, computed from the position snapshot.
	 * @private
	 */
	_angleOf(corner) {
		let u = this._edgeVector(corner.halfedge.prev).unit();
		let v = this._edgeVector(corner.halfedge.next).negated().unit();
		return Math.acos(Math.max(-1, Math.min(1, u.dot(v))));
	}

	/**
	 * Euclidean vector along a halfedge from its base vertex to its tip.
	 * @private
	 */
	_edgeVector(h) {
		let a = this._positions[h.vertex.index];
		let b = this._positions[h.next.vertex.index];
		return b.minus(a);
	}

	/**
	 * Computes the logarithmic map centered on sourceIndex.
	 * @method module:Projects.VectorHeatLogMap#compute
	 * @param {number} sourceIndex Index of the source vertex.
	 * @param {number} [sourceAngle=0] Finite bearing (radians) of the marker's
	 * positive horizontal axis in the source intrinsic chart.
	 * @returns {Object} `{xy, radius, valid}` where xy is a length-2V
	 * Float64Array of 2D log coordinates, radius a length-V Float64Array of
	 * heat-method geodesic distances and valid a length-V Uint8Array.
	 */
	compute(sourceIndex, sourceAngle = 0) {
		if (this._disposed) throw new Error('VectorHeatLogMap: solver has been disposed');
		let V = this._mesh.vertices.length;
		if (!Number.isInteger(sourceIndex) || sourceIndex < 0 || sourceIndex >= V) {
			throw new Error('VectorHeatLogMap: sourceIndex must be an integer in [0, V)');
		}
		if (typeof sourceAngle !== 'number' || !Number.isFinite(sourceAngle)) {
			throw new Error('VectorHeatLogMap: sourceAngle must be a finite number');
		}

		this._ensureFactors();
		let mesh = this._mesh;
		let e1 = this._e1, e2 = this._e2;

		// --- two short-time connection heat solves, sharing one factorization ---
		let radialRHS = this._buildRadialRHS(sourceIndex);
		let rho = this._heatFactor.solvePositiveDefinite(radialRHS);
		this._solves++;
		radialRHS.delete();

		let horizontalRHS = ComplexDenseMatrix.zeros(V, 1);
		let sourceHorizontal = new Complex(Math.cos(sourceAngle), Math.sin(sourceAngle));
		horizontalRHS.set(sourceHorizontal, sourceIndex);
		sourceHorizontal.delete();
		let horizontal = this._heatFactor.solvePositiveDefinite(horizontalRHS);
		this._solves++;
		horizontalRHS.delete();
		pruneRegistry();

		// --- divergence of the normalized radial field, built in 3D ---
		let divergence = new Float64Array(V);
		let complexToVector = (z, i) => e1[i].times(z.re).plus(e2[i].times(z.im));
		let tick = 0;
		for (let face of mesh.faces) {
			let faceVertices = [...face.adjacentVertices()];
			let normal = this._faceNormal(face);

			let field = new Vector();
			for (let v of faceVertices) {
				let z = rho.get(v.index);
				let tangent = complexToVector(z, v.index);
				tangent = tangent.minus(normal.times(tangent.dot(normal)));
				field.incrementBy(tangent);
				z.delete();
			}
			field.divideBy(3);
			let defined = field.norm() > 1e-12;
			if (defined) field.normalize();

			if (defined) {
				for (let h of face.adjacentHalfedges()) {
					let edgeA = this._edgeVector(h);
					let edgeB = this._edgeVector(h.prev.twin);
					let cotA = this._cotan(h);
					let cotB = this._cotan(h.prev);
					divergence[h.vertex.index] += 0.5 * (cotA * edgeA.dot(field) + cotB * edgeB.dot(field));
				}
			}
			if ((++tick) % 64 === 0) pruneRegistry();
		}
		pruneRegistry();

		// --- scalar Poisson solve L phi = -div(R) ---
		let poissonRHS = DenseMatrix.zeros(V, 1);
		for (let i = 0; i < V; i++) poissonRHS.set(-divergence[i], i, 0);
		let phi = this._laplaceFactor.solvePositiveDefinite(poissonRHS);
		this._solves++;
		poissonRHS.delete();
		pruneRegistry();

		// Distance is defined up to a constant; pin it per component with its
		// minimum. The source component minimum is forced to zero at the source.
		let radius = new Float64Array(V);
		let componentMin = new Float64Array(this._components.length).fill(Infinity);
		for (let i = 0; i < V; i++) {
			let c = this._component[i];
			let value = phi.get(i, 0);
			radius[i] = value;
			if (value < componentMin[c]) componentMin[c] = value;
		}
		for (let i = 0; i < V; i++) radius[i] -= componentMin[this._component[i]];
		phi.delete();
		pruneRegistry();

		// --- assemble log coordinates, validity and unreachable components ---
		let xy = new Float64Array(2 * V);
		let valid = new Uint8Array(V);
		let sourceComponent = this._component[sourceIndex];
		let EPS = 1e-300;

		for (let i = 0; i < V; i++) {
			if (this._component[i] !== sourceComponent) {
				xy[2 * i] = 0;
				xy[2 * i + 1] = 0;
				radius[i] = Infinity;
				valid[i] = 0;
				continue;
			}

			let rz = rho.get(i);
			let hz = horizontal.get(i);
			let rre = rz.re, rim = rz.im, hre = hz.re, him = hz.im;
			rz.delete();
			hz.delete();

			if (i === sourceIndex) {
				xy[2 * i] = 0;
				xy[2 * i + 1] = 0;
				radius[i] = 0;
				valid[i] = 1;
				continue;
			}

			// Bearing comes from the relative phase of the radial and horizontal
			// fields, never from a single local complex phase.
			let phaseDefined = Number.isFinite(rre) && Number.isFinite(rim) &&
				Number.isFinite(hre) && Number.isFinite(him) &&
				(rre * rre + rim * rim) > EPS &&
				(hre * hre + him * him) > EPS;

			if (!phaseDefined || !Number.isFinite(radius[i])) {
				xy[2 * i] = 0;
				xy[2 * i + 1] = 0;
				valid[i] = 0;
				if (!Number.isFinite(radius[i])) radius[i] = Infinity;
				continue;
			}

			let angle = Math.atan2(rim, rre) - Math.atan2(him, hre);
			let r = radius[i];
			xy[2 * i] = r * Math.cos(angle);
			xy[2 * i + 1] = r * Math.sin(angle);
			valid[i] = 1;
		}

		rho.delete();
		horizontal.delete();
		pruneRegistry();

		// Guarantee no NaN escapes.
		for (let i = 0; i < V; i++) {
			if (!Number.isFinite(xy[2 * i]) || !Number.isFinite(xy[2 * i + 1])) {
				xy[2 * i] = 0;
				xy[2 * i + 1] = 0;
				valid[i] = 0;
			}
		}

		return { xy, radius, valid };
	}

	/**
	 * Face normal consistent with the input winding.
	 * @private
	 */
	_faceNormal(face) {
		let u = this._edgeVector(face.halfedge);
		let v = this._edgeVector(face.halfedge.prev).negated();
		return u.cross(v).unit();
	}

	/**
	 * Cotangent of the angle opposite a halfedge, zero on a boundary halfedge.
	 * @private
	 */
	_cotan(h) {
		if (h.onBoundary) return 0;
		let u = this._edgeVector(h.prev);
		let v = this._edgeVector(h.next).negated();
		return u.dot(v) / u.cross(v).norm();
	}

	/**
	 * Cumulative factorization and solve counts, proving reuse across queries.
	 * @method module:Projects.VectorHeatLogMap#stats
	 * @returns {Object} `{factorizations, solves}`.
	 */
	stats() {
		return {
			factorizations: this._factorizations,
			solves: this._solves
		};
	}

	/**
	 * Releases every emscripten heap object owned by this solver. The solver is
	 * unusable afterwards; other solvers are never touched.
	 * @method module:Projects.VectorHeatLogMap#dispose
	 */
	dispose() {
		if (this._disposed) return;
		for (let object of this._owned) {
			if (object && object.data && typeof object.data.isDeleted === 'function' &&
				!object.data.isDeleted()) {
				object.delete();
			}
		}
		// Drop our (now freed) handles from the global registry without deleting
		// anything that belongs to another solver.
		let owned = new Set(this._owned);
		memoryManager.objectList = memoryManager.objectList.filter(o => !owned.has(o));
		this._owned.length = 0;
		this._heatFactor = null;
		this._laplaceFactor = null;
		this._heatMatrix = null;
		this._laplaceMatrix = null;
		this._disposed = true;
	}
}

module.exports = VectorHeatLogMap;
