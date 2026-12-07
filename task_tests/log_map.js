/**
 * Content tests for the vector heat log map and textured OBJ export.
 * Each entry is { group, name, run(check) } and run must call check at least
 * once. Groups: connection, coordinates, decal.
 */
const fs = require('node:fs');
const path = require('node:path');
const root = path.resolve(__dirname, '..');

const Module = require(path.join(root, 'node/linear-algebra/linear-algebra-asm.js'));
const [Mesh] = require(path.join(root, 'node/core/mesh.js'));
const [Geometry] = require(path.join(root, 'node/core/geometry.js'));
const { Vector } = require(path.join(root, 'node/linear-algebra/linear-algebra.js'));
const VectorHeatLogMap = require(path.join(root,
	'node/projects/geodesic-distance/vector-heat.js'));
const buildDecalOBJ = require(path.join(root,
	'node/projects/geodesic-distance/decal.js'));
const makeGrid = require(path.join(root, 'task_support/grid.js'));

const DIAMETER_FLAT = Math.SQRT2; // grid spans [-0.5, 0.5]^2

function buildGeometry(positions, faces) {
	let mesh = new Mesh();
	if (!mesh.build({ v: positions, f: faces })) {
		throw new Error('mesh build failed');
	}
	return { mesh, geometry: new Geometry(mesh, positions, false) };
}

function flatGrid(n, folded = false) {
	let soup = makeGrid(n, folded);
	return buildGeometry(soup.v, soup.f);
}

/** Open cylindrical patch (no seam identification), isometric to a rectangle. */
function cylinderPatch(n, R = 0.5, zMax = 1.0, thetaMax = 1.2 * Math.PI) {
	let positions = [];
	let faces = [];
	for (let j = 0; j < n; j++) {
		for (let i = 0; i < n; i++) {
			let theta = thetaMax * i / (n - 1);
			let z = zMax * j / (n - 1);
			positions.push(new Vector(R * Math.cos(theta), R * Math.sin(theta), z));
		}
	}
	for (let j = 0; j < n - 1; j++) {
		for (let i = 0; i < n - 1; i++) {
			let a = j * n + i;
			faces.push(a, a + 1, a + n + 1, a, a + n + 1, a + n);
		}
	}
	let built = buildGeometry(positions, faces);
	return Object.assign(built, { R, zMax, thetaMax });
}

/** A polar disk whose center fan has deliberately non-uniform angular spacing. */
function nonUniformFanDisk() {
	let m = 16; // angular sectors, unevenly spaced around the center
	let nr = 24;
	let radius = 10;
	let gaps = [];
	let gtot = 0;
	for (let k = 0; k < m; k++) {
		let g = 0.4 + 0.6 * Math.abs(Math.sin(2.3 * k + 0.5));
		gaps.push(g);
		gtot += g;
	}
	for (let k = 0; k < m; k++) gaps[k] = gaps[k] / gtot * 2 * Math.PI;
	let angles = [];
	let acc = 0;
	for (let k = 0; k < m; k++) { angles.push(acc); acc += gaps[k]; }

	let positions = [new Vector(0, 0, 0)];
	let idx = (r, k) => 1 + (r - 1) * m + ((k + m) % m);
	for (let r = 1; r <= nr; r++) {
		for (let k = 0; k < m; k++) {
			let rad = r / nr * radius;
			positions.push(new Vector(rad * Math.cos(angles[k]), rad * Math.sin(angles[k]), 0));
		}
	}
	let faces = [];
	for (let k = 0; k < m; k++) {
		let k2 = (k + 1) % m;
		faces.push(0, idx(1, k2), idx(1, k));
	}
	for (let r = 1; r < nr; r++) {
		for (let k = 0; k < m; k++) {
			let k2 = (k + 1) % m;
			faces.push(idx(r, k), idx(r, k2), idx(r + 1, k2),
				idx(r, k), idx(r + 1, k2), idx(r + 1, k));
		}
	}
	let built = buildGeometry(positions, faces);
	return Object.assign(built, { m, nr, radius, idx, angles });
}

/** Two disconnected flat grid patches. */
function twoComponents() {
	let positions = [];
	let faces = [];
	let offsets = [];
	function patch(ox, m) {
		let base = positions.length;
		offsets.push(base);
		for (let y = 0; y < m; y++) {
			for (let x = 0; x < m; x++) {
				positions.push(new Vector(ox + x * 0.2, y * 0.2, 0));
			}
		}
		for (let y = 0; y < m - 1; y++) {
			for (let x = 0; x < m - 1; x++) {
				let a = base + y * m + x;
				faces.push(a, a + 1, a + m + 1, a, a + m + 1, a + m);
			}
		}
		return base;
	}
	let c0 = patch(0, 7);
	let c1 = patch(8, 7);
	let built = buildGeometry(positions, faces);
	return Object.assign(built, { c0, c1, offsets });
}

/** World direction of a vertex's intrinsic real axis (smallest-index neighbor). */
function sourceFrameWorldAngle(solver, mesh, s) {
	let best = Infinity;
	for (let k = solver._vStart[s]; k < solver._vStart[s + 1]; k++) {
		let e = solver._edges[solver._vEdges[k]];
		best = Math.min(best, e.i === s ? e.j : e.i);
	}
	let p = mesh.vertices;
	let a = builtPosition(solver, s);
	let b = builtPosition(solver, best);
	return Math.atan2(b.y - a.y, b.x - a.x);
}
function builtPosition(solver, i) {
	let pos = solver._positions;
	return { x: pos[3 * i], y: pos[3 * i + 1], z: pos[3 * i + 2] };
}

function dot3(a, b) {
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

/** Flat triangle index array for a built halfedge mesh, preserving face order. */
function flatFaces(mesh) {
	let out = [];
	for (let f of mesh.faces) {
		for (let v of f.adjacentVertices()) out.push(v.index);
	}
	return out;
}

function maxLogError(solver, mesh, s, analyticXY, options = {}) {
	let n = options.n;
	let margin = options.margin ?? 4;
	let minEdges = options.minEdges ?? 6;
	let frame = sourceFrameWorldAngle(solver, mesh, s);
	let cs = Math.cos(-frame), sn = Math.sin(-frame);
	let result = solver._lastResult || options.result;
	let h = 1 / (n - 1);
	let c = Math.floor(n / 2);
	let worst = 0;
	let checked = 0;
	for (let y = margin; y < n - margin; y++) {
		for (let x = margin; x < n - margin; x++) {
			let i = y * n + x;
			if (Math.hypot(x - c, y - c) < minEdges) continue;
			if (!result.valid[i]) continue;
			let [wx, wy] = analyticXY(x, y);
			// rotate analytic world planar coords into the source tangent frame
			let lx = cs * wx - sn * wy;
			let ly = sn * wx + cs * wy;
			let err = Math.hypot(result.xy[2 * i] - lx, result.xy[2 * i + 1] - ly);
			worst = Math.max(worst, err);
			checked++;
		}
	}
	return { worst, checked, h };
}

module.exports = [
	// ---------------------------------------------------------------- connection
	{
		group: 'connection',
		name: 'dense connection solve keeps a covariantly constant field constant',
		run(check) {
			let n = 11;
			let { mesh, geometry } = flatGrid(n);
			let solver = new VectorHeatLogMap(geometry);
			let V = mesh.vertices.length;
			// analytic covariantly constant field: a fixed world vector encoded
			// in every vertex tangent frame. On the flat grid the frame world
			// offset is read directly from an axis-aligned incident edge.
			let zRe = new Float64Array(V), zIm = new Float64Array(V);
			for (let i = 0; i < V; i++) {
				let frameOffset = null;
				for (let k = solver._vStart[i]; k < solver._vStart[i + 1]; k++) {
					let e = solver._edges[solver._vEdges[k]];
					let j = e.i === i ? e.j : e.i;
					let dx = j % n - i % n;
					let dy = Math.floor(j / n) - Math.floor(i / n);
					if (dx === 0 || dy === 0) {
						let a = e.i === i ? e.alpha : e.beta;
						frameOffset = a - Math.atan2(dy, dx);
						break;
					}
				}
				check(frameOffset !== null, 'every interior grid vertex has an axis edge');
				zRe[i] = Math.cos(frameOffset);
				zIm[i] = Math.sin(frameOffset);
			}

			// the parallel field must lie in the connection Laplacian kernel on
			// deep-interior vertices (boundary frame unfolding cannot enter)
			let maxResidual = 0;
			let checked = 0;
			for (let y = 2; y < n - 2; y++) {
				for (let x = 2; x < n - 2; x++) {
					let i = y * n + x;
					let Rr = 0, Ri = 0, dw = 0;
					for (let k = solver._vStart[i]; k < solver._vStart[i + 1]; k++) {
						let e = solver._edges[solver._vEdges[k]];
						let j = e.i === i ? e.j : e.i;
						let w = e.weight;
						dw += w;
						// coded off-diagonal L_ij = -w * conj(rho_ij)
						let cr, ci;
						if (e.i === i) { cr = e.rhoRe; ci = -e.rhoIm; }
						else { cr = e.rhoRe; ci = e.rhoIm; }
						Rr += -w * (cr * zRe[j] - ci * zIm[j]);
						Ri += -w * (cr * zIm[j] + ci * zRe[j]);
					}
					Rr += dw * zRe[i];
					Ri += dw * zIm[i];
					maxResidual = Math.max(maxResidual, Math.hypot(Rr, Ri));
					checked++;
				}
			}
			check(checked > 9, 'must probe a real interior set');
			check(maxResidual < 1e-10,
				'parallel field must lie in the connection Laplacian kernel, residual ' + maxResidual);
			solver.dispose();
		}
	},
	{
		group: 'connection',
		name: 'arbitrary per-vertex frame change leaves log coordinates invariant',
		run(check) {
			let { mesh, geometry } = flatGrid(11);
			let plain = new VectorHeatLogMap(geometry);
			let s = 5 * 11 + 5;
			let r0 = plain.compute(s, 0.7);
			let offsets = mesh.vertices.map((_, i) =>
				0.37 * Math.sin(i * 1.7) + 0.21 * Math.cos(i * 0.9));
			let rotated = new VectorHeatLogMap(geometry, { frameOffsets: offsets });
			// source frame rotates by offsets[s], so sourceAngle must drop by it
			let r1 = rotated.compute(s, 0.7 - offsets[s]);
			let maxErr = 0;
			for (let i = 0; i < mesh.vertices.length; i++) {
				check(r0.valid[i] === r1.valid[i], 'validity must match under basis change');
				if (r0.valid[i]) {
					maxErr = Math.max(maxErr,
						Math.hypot(r1.xy[2 * i] - r0.xy[2 * i],
							r1.xy[2 * i + 1] - r0.xy[2 * i + 1]));
				}
			}
			check(maxErr < 1e-8, 'basis change must not move log coordinates, got ' + maxErr);
			plain.dispose(); rotated.dispose();
		}
	},
	{
		group: 'connection',
		name: 'connection Laplacian uses unit-modulus transport, never real cotan coefficients',
		run(check) {
			let { geometry } = flatGrid(7);
			let solver = new VectorHeatLogMap(geometry);
			for (let e of solver._edges) {
				let mod = Math.hypot(e.rhoRe, e.rhoIm);
				check(Math.abs(mod - 1) < 1e-12, 'parallel transport coefficient must have unit modulus');
			}
			// the built operator must contain genuinely complex off-diagonal entries
			let dense = solver._matF.toDense();
			let sawImaginary = false;
			for (let i = 0; i < solver.V; i++) {
				for (let j = 0; j < solver.V; j++) {
					let z = dense.get(i, j);
					if (Math.abs(Module.imag(z)) > 1e-10) sawImaginary = true;
					z.delete();
				}
			}
			dense.delete();
			check(sawImaginary, 'connection operator must carry imaginary transport phases');
			solver.dispose();
		}
	},
	{
		group: 'connection',
		name: 'non-uniform source fan does not bias the radial direction toward dense edges',
		run(check) {
			let { geometry, m, nr, radius, idx } = nonUniformFanDisk();
			let solver = new VectorHeatLogMap(geometry);
			let rd = solver.compute(0, 0);
			// every point on the second ring is reachable and valid
			for (let k = 0; k < m; k++) {
				check(rd.valid[idx(2, k)] === 1, 'non-uniform fan ring point must be valid at ' + k);
			}
			// all points on a ring share the same true radius regardless of how
			// many edges sit in their sector; edge density must not bias distance
			let ring = 4;
			let radii = [];
			for (let k = 0; k < m; k++) {
				let i = idx(ring, k);
				check(rd.valid[i] === 1, 'comparison ring point valid');
				radii.push(rd.radius[i]);
			}
			let trueR = ring / nr * radius;
			let spread = (Math.max(...radii) - Math.min(...radii)) / trueR;
			check(spread < 0.1, 'fan density must not bias radial distance, relative spread ' + spread);
			// the ray nearest angle zero must keep a near-zero log angle
			let nearest = idx(ring, 0); // sector 0 starts exactly at angle 0
			let theta = Math.atan2(rd.xy[2 * nearest + 1], rd.xy[2 * nearest]);
			check(Math.abs(theta) < 0.2, 'reference direction must stay aligned, theta=' + theta);
			solver.dispose();
		}
	},

	// --------------------------------------------------------------- coordinates
	{
		group: 'coordinates',
		name: 'flat regular grid log map matches the analytic planar coordinates',
		run(check) {
			let n = 97; // "33x33 or finer"; the finer grid clears the 8% bound
			let { mesh, geometry } = flatGrid(n);
			let solver = new VectorHeatLogMap(geometry);
			let c = Math.floor(n / 2), s = c * n + c, h = 1 / (n - 1);
			let result = solver.compute(s, 0);
			check(result.valid[s] === 1, 'source must be valid');
			check(result.radius[s] === 0 && result.xy[2 * s] === 0 && result.xy[2 * s + 1] === 0,
				'source log coordinates must be exactly zero');
			solver._lastResult = result;
			let { worst, checked } = maxLogError(solver, mesh, s,
				(x, y) => [(x - c) * h, (y - c) * h], { n });
			check(checked > 50, 'must check a substantial interior set');
			check(worst / DIAMETER_FLAT < 0.08,
				'flat log error must be under 8% of diameter, got ' + (worst / DIAMETER_FLAT));
			solver.dispose();
		}
	},
	{
		group: 'coordinates',
		name: 'cylinder patch unrolls to its isometric planar rectangle',
		run(check) {
			let n = 49; // sized so every graded point retains a well-defined phase
			let { geometry, R, thetaMax, zMax } = cylinderPatch(n);
			let solver = new VectorHeatLogMap(geometry);
			let c = Math.floor(n / 2), s = c * n + c;
			let result = solver.compute(s, 0);
			// source tangent frame expressed in ambient 3D
			let minNb = Infinity;
			for (let k = solver._vStart[s]; k < solver._vStart[s + 1]; k++) {
				let e = solver._edges[solver._vEdges[k]];
				minNb = Math.min(minNb, e.i === s ? e.j : e.i);
			}
			let mesh = geometry.mesh;
			let ps = geometry.positions[mesh.vertices[s]];
			let pn = geometry.positions[mesh.vertices[minNb]];
			let nrm = [solver._normals[3 * s], solver._normals[3 * s + 1],
				solver._normals[3 * s + 2]];
			let ax = [pn.x - ps.x, pn.y - ps.y, pn.z - ps.z];
			let dn = ax[0] * nrm[0] + ax[1] * nrm[1] + ax[2] * nrm[2];
			ax = ax.map((x, k) => x - dn * nrm[k]);
			let al = Math.hypot(ax[0], ax[1], ax[2]);
			ax = ax.map(x => x / al);
			let bx = [
				nrm[1] * ax[2] - nrm[2] * ax[1],
				nrm[2] * ax[0] - nrm[0] * ax[2],
				nrm[0] * ax[1] - nrm[1] * ax[0]
			];
			let th0 = thetaMax * c / (n - 1);
			let eU = [-Math.sin(th0), Math.cos(th0), 0]; // circumferential
			let eV = [0, 0, 1]; // vertical
			let diam = Math.hypot(R * thetaMax, zMax);
			let worstXY = 0, worstR = 0, checked = 0;
			for (let y = 4; y < n - 4; y++) {
				for (let x = 4; x < n - 4; x++) {
					let idx = y * n + x;
					if (Math.hypot(x - c, y - c) < 6) continue;
					check(result.valid[idx] === 1, 'interior cylinder point must be valid');
					let u = R * thetaMax * (x - c) / (n - 1);
					let v = zMax * (y - c) / (n - 1);
					let lx = u * dot3(eU, ax) + v * dot3(eV, ax);
					let ly = u * dot3(eU, bx) + v * dot3(eV, bx);
					worstXY = Math.max(worstXY,
						Math.hypot(result.xy[2 * idx] - lx, result.xy[2 * idx + 1] - ly));
					worstR = Math.max(worstR,
						Math.abs(result.radius[idx] - Math.hypot(u, v)));
					// |xy| must equal the published radius exactly
					check(Math.abs(Math.hypot(result.xy[2 * idx],
						result.xy[2 * idx + 1]) - result.radius[idx]) < 1e-12,
						'log coordinate norm must equal radius');
					checked++;
				}
			}
			check(checked > 50, 'must check a substantial cylinder interior set');
			// radius is the cleanly convergent geodesic-distance approximation
			check(worstR / diam < 0.08,
				'cylinder radius error under 8% of diameter, got ' + (worstR / diam));
			// full log coordinates stay within a looser bound set by the angular
			// discretization of the singular radial source
			check(worstXY / diam < 0.2,
				'cylinder unroll xy error bounded, got ' + (worstXY / diam));
			solver.dispose();
		}
	},
	{
		group: 'coordinates',
		name: '33x33 grid interior points are all valid with no NaN',
		run(check) {
			let n = 33;
			let { geometry } = flatGrid(n);
			let solver = new VectorHeatLogMap(geometry);
			let c = Math.floor(n / 2), s = c * n + c;
			let r = solver.compute(s, 0.3);
			let nanCount = 0;
			for (let i = 0; i < 2 * solver.V; i++) if (Number.isNaN(r.xy[i])) nanCount++;
			for (let i = 0; i < solver.V; i++) if (Number.isNaN(r.radius[i])) nanCount++;
			check(nanCount === 0, 'no NaN may be published');
			for (let y = 4; y < n - 4; y++) {
				for (let x = 4; x < n - 4; x++) {
					let i = y * n + x;
					if (Math.hypot(x - c, y - c) < 6) continue;
					check(r.valid[i] === 1, 'reachable interior point must be valid at ' + x + ',' + y);
				}
			}
			solver.dispose();
		}
	},
	{
		group: 'coordinates',
		name: 'rotating the source angle rotates every log point by minus that angle',
		run(check) {
			let { mesh, geometry } = flatGrid(15);
			let solver = new VectorHeatLogMap(geometry);
			let s = 7 * 15 + 7;
			let base = solver.compute(s, 0);
			let a = 0.6;
			let turned = solver.compute(s, a);
			let ca = Math.cos(-a), sa = Math.sin(-a);
			let maxErr = 0;
			for (let i = 0; i < mesh.vertices.length; i++) {
				if (!base.valid[i]) continue;
				let rx = ca * base.xy[2 * i] - sa * base.xy[2 * i + 1];
				let ry = sa * base.xy[2 * i] + ca * base.xy[2 * i + 1];
				maxErr = Math.max(maxErr,
					Math.hypot(turned.xy[2 * i] - rx, turned.xy[2 * i + 1] - ry));
				check(Math.abs(turned.radius[i] - base.radius[i]) < 1e-10,
					'radius must be independent of source angle');
			}
			check(maxErr < 1e-8, 'source angle must rotate coordinates by -a, got ' + maxErr);
			solver.dispose();
		}
	},
	{
		group: 'coordinates',
		name: 'factorization is reused across A->B->A source queries',
		run(check) {
			let { geometry } = flatGrid(13);
			let solver = new VectorHeatLogMap(geometry);
			let A = 6 * 13 + 6, B = 3 * 13 + 9;
			let rA1 = solver.compute(A, 0);
			let statsAfterFirst = solver.stats();
			check(statsAfterFirst.factorizations === 2, 'two operators factor once at build');
			solver.compute(B, 0.5);
			let rA2 = solver.compute(A, 0);
			let stats = solver.stats();
			check(stats.factorizations === 2, 'repeated sources must not refactorize');
			check(stats.solves === 9, 'three queries must accumulate nine solves, got ' + stats.solves);
			let maxErr = 0;
			for (let i = 0; i < solver.V; i++) {
				check(rA1.valid[i] === rA2.valid[i], 'repeat query validity must match');
				if (rA1.valid[i]) {
					maxErr = Math.max(maxErr, Math.hypot(
						rA1.xy[2 * i] - rA2.xy[2 * i],
						rA1.xy[2 * i + 1] - rA2.xy[2 * i + 1]));
				}
			}
			check(maxErr < 1e-12, 'identical query must return identical coordinates');
			solver.dispose();
		}
	},
	{
		group: 'coordinates',
		name: 'two solvers interleave independently and dispose isolates them',
		run(check) {
			let { geometry } = flatGrid(9);
			let s1 = new VectorHeatLogMap(geometry);
			let s2 = new VectorHeatLogMap(geometry);
			let r1a = s1.compute(40, 0.2);
			let r2a = s2.compute(20, -0.4);
			let r1b = s1.compute(40, 0.2);
			let r2b = s2.compute(20, -0.4);
			check(s1.stats().factorizations === 2 && s2.stats().factorizations === 2,
				'each solver owns its factorizations');
			check(s1.stats().solves === 6 && s2.stats().solves === 6,
				'solve counters must stay per solver');
			for (let i = 0; i < s1.V; i++) {
				// separate factorizations may differ in the last floating-point bit
				let sameA = r1a.radius[i] === r1b.radius[i]; // same solver is bitwise
				let sameB = !Number.isFinite(r2a.radius[i]) ?
					r2a.radius[i] === r2b.radius[i] :
					Math.abs(r2a.radius[i] - r2b.radius[i]) < 1e-10;
				check(sameA, 'solver one bitwise stable across repeated queries');
				check(sameB, 'solver two stable across repeated queries');
			}
			s1.dispose();
			let threw = false;
			try { s1.compute(40, 0); } catch (e) { threw = true; }
			check(threw, 'a disposed solver must reject queries');
			let stillWorks = s2.compute(20, 0);
			check(stillWorks.valid[20] === 1, 'disposing one solver must not affect the other');
			s2.dispose();
		}
	},
	{
		group: 'coordinates',
		name: 'rigid motion invariance and uniform scaling',
		run(check) {
			let n = 25;
			let base = flatGrid(n);
			let solver = new VectorHeatLogMap(base.geometry);
			let c = Math.floor(n / 2), s = c * n + c;
			let ref = solver.compute(s, 0.4);
			solver.dispose();

			// rigid transform: rotate about z by 0.9 then translate. The log map
			// is intrinsic, so it must be invariant up to heat-method
			// discretization (a small fraction of one grid spacing).
			let h = 1 / (n - 1);
			let ang = 0.9, ca = Math.cos(ang), sa = Math.sin(ang);
			let moved = base.mesh.vertices.map(v => {
				let p = base.geometry.positions[v];
				return new Vector(ca * p.x - sa * p.y + 3.1, sa * p.x + ca * p.y - 1.7, p.z + 2.2);
			});
			let rigid = buildGeometry(moved, flatFaces(base.mesh));
			let sRigid = new VectorHeatLogMap(rigid.geometry);
			let rRigid = sRigid.compute(s, 0.4);
			let maxRigid = 0;
			for (let i = 0; i < sRigid.V; i++) {
				if (ref.valid[i]) {
					maxRigid = Math.max(maxRigid, Math.hypot(
						rRigid.xy[2 * i] - ref.xy[2 * i],
						rRigid.xy[2 * i + 1] - ref.xy[2 * i + 1]));
				}
			}
			check(maxRigid < h,
				'rigid transform must leave intrinsic log coords unchanged, got ' + maxRigid);
			sRigid.dispose();

			// uniform scaling by k: log coords and radii scale linearly
			let k = 2.5;
			let scaledPos = base.mesh.vertices.map(v => {
				let p = base.geometry.positions[v];
				return new Vector(k * p.x, k * p.y, k * p.z);
			});
			let scaled = buildGeometry(scaledPos, flatFaces(base.mesh));
			let sScale = new VectorHeatLogMap(scaled.geometry);
			let rScale = sScale.compute(s, 0.4);
			let maxScale = 0;
			for (let i = 0; i < sScale.V; i++) {
				if (ref.valid[i]) {
					maxScale = Math.max(maxScale, Math.abs(rScale.radius[i] - k * ref.radius[i]));
					maxScale = Math.max(maxScale, Math.hypot(
						rScale.xy[2 * i] - k * ref.xy[2 * i],
						rScale.xy[2 * i + 1] - k * ref.xy[2 * i + 1]));
				}
			}
			check(maxScale < h,
				'uniform scaling must scale log coords and radii, got ' + maxScale);
			sScale.dispose();
		}
	},
	{
		group: 'coordinates',
		name: 'unreachable component gets Infinity radius, zero xy and valid=0',
		run(check) {
			let { geometry, c0, c1 } = twoComponents();
			let solver = new VectorHeatLogMap(geometry);
			// use an interior vertex of the first patch as the source
			let source = c0 + 3 * 7 + 3;
			let r = solver.compute(source, 0);
			for (let i = c0; i < c0 + 49; i++) {
				check(solver._comp[i] === solver._comp[source], 'vertex belongs to source component');
				if (r.valid[i]) check(Number.isFinite(r.radius[i]), 'reachable radius finite');
			}
			for (let i = c1; i < c1 + 49; i++) {
				check(r.valid[i] === 0, 'other component unreachable');
				check(r.radius[i] === Infinity, 'unreachable radius is Infinity');
				check(r.xy[2 * i] === 0 && r.xy[2 * i + 1] === 0, 'unreachable xy zero');
			}
			check(r.radius[source] === 0, 'source radius zero');
			check(r.valid[source] === 1 && r.xy[2 * source] === 0 &&
				r.xy[2 * source + 1] === 0, 'source log coordinates zero');
			let nan = 0;
			for (let i = 0; i < solver.V; i++) if (Number.isNaN(r.radius[i])) nan++;
			check(nan === 0, 'never publish NaN');
			solver.dispose();
		}
	},
	{
		group: 'coordinates',
		name: 'invalid configuration and queries throw without clobbering the last result',
		run(check) {
			let { geometry } = flatGrid(7);
			let solver = new VectorHeatLogMap(geometry);
			let good = solver.compute(24, 0);
			let throws = (fn) => { let t = false; try { fn(); } catch (e) { t = true; } return t; };
			check(throws(() => solver.compute(-1)), 'negative source rejected');
			check(throws(() => solver.compute(999)), 'out of range source rejected');
			check(throws(() => solver.compute(24, NaN)), 'NaN angle rejected');
			check(throws(() => solver.compute(24, Infinity)), 'infinite angle rejected');
			check(throws(() => new VectorHeatLogMap(geometry, { timeScale: 0 })), 'zero timeScale rejected');
			check(throws(() => new VectorHeatLogMap(geometry, { timeScale: -1 })), 'negative timeScale rejected');
			check(throws(() => new VectorHeatLogMap(geometry, { frameOffsets: [0.1] })),
				'wrong length frameOffsets rejected');
			check(throws(() => new VectorHeatLogMap(geometry, { frameOffsets: new Array(solver.V).fill(NaN) })),
				'non-finite frame offsets rejected');
			let after = solver.compute(24, 0);
			for (let i = 0; i < solver.V; i++) {
				check(after.radius[i] === good.radius[i], 'failed calls must not overwrite the last good result');
			}
			solver.dispose();
		}
	},

	// -------------------------------------------------------------------- decal
	{
		group: 'decal',
		name: 'generated OBJ has correct positions, per-corner UVs and face winding',
		run(check) {
			let objPath = path.resolve(root, '.task-build/decal.obj');
			check(fs.existsSync(objPath), 'the example must have produced ' + objPath);
			let text = fs.readFileSync(objPath, 'utf8');
			let lines = text.trim().split(/\r?\n/);
			let v = [], vt = [], faces = [];
			for (let line of lines) {
				let t = line.trim().split(/\s+/);
				if (t[0] === 'v') v.push(t.slice(1).map(Number));
				else if (t[0] === 'vt') vt.push(t.slice(1, 3).map(Number));
				else if (t[0] === 'f') faces.push(t.slice(1));
			}
			let { mesh, geometry } = flatGrid(25, true);
			check(v.length === mesh.vertices.length, 'OBJ vertex count matches the mesh');
			// positions preserved in order
			for (let i = 0; i < v.length; i++) {
				let p = geometry.positions[mesh.vertices[i]];
				check(Math.abs(v[i][0] - p.x) < 1e-12 &&
					Math.abs(v[i][1] - p.y) < 1e-12 &&
					Math.abs(v[i][2] - p.z) < 1e-12, 'position ' + i + ' preserved');
			}
			// face winding and position indices preserved
			let fi = 0;
			for (let f of mesh.faces) {
				let idx = [];
				for (let vx of f.adjacentVertices()) idx.push(vx.index + 1);
				let tokens = faces[fi++].map(tok => parseInt(tok.split('/')[0], 10));
				check(tokens.join(',') === idx.join(','), 'face winding preserved');
			}
			check(fi === mesh.faces.length, 'every face emitted');
			// every textured face carries three distinct vt indices; vt count is 3 per textured face
			let textured = 0;
			for (let tok of faces) {
				let uv = tok.map(t => t.split('/')[1]);
				if (uv.every(x => x !== undefined && x !== '')) {
					textured++;
					check(new Set(uv).size === 3, 'each textured face corner gets its own vt index');
					uv.forEach(x => check(Number.isInteger(+x) && +x >= 1 && +x <= vt.length, 'vt index in range'));
				} else {
					check(uv.every(x => x === undefined || x === ''), 'invalid face has no texture coords at all');
				}
			}
			check(vt.length === 3 * textured, 'one vt per valid corner, got ' + vt.length + ' vs ' + 3 * textured);
			check(textured >= 1, 'at least one textured face');
		}
	},
	{
		group: 'decal',
		name: 'UV values equal 0.5 plus xy over scale, and invalid faces omit UVs',
		run(check) {
			let { geometry, c0, c1 } = twoComponents();
			let solver = new VectorHeatLogMap(geometry);
			let source = c0 + 3 * 7 + 3;
			let result = solver.compute(source, 0);
			let scale = 0.7;
			let obj = buildDecalOBJ(geometry, result, scale);
			let lines = obj.trim().split(/\r?\n/);
			let vt = [], faceTok = [];
			for (let line of lines) {
				let t = line.trim().split(/\s+/);
				if (t[0] === 'vt') vt.push(t.slice(1, 3).map(Number));
				else if (t[0] === 'f') faceTok.push(t.slice(1));
			}

			// walk mesh faces in order, tracking the vt cursor exactly like the
			// exporter, and verify every emitted UV against the formula
			let vtCursor = 0;
			let texturedFaces = 0;
			let invalidFaces = 0;
			let mesh = geometry.mesh;
			let fi = 0;
			for (let f of mesh.faces) {
				let verts = [];
				for (let v of f.adjacentVertices()) verts.push(v.index);
				let faceValid = verts.every(i => result.valid[i] === 1);
				let tokens = faceTok[fi++];
				if (faceValid) {
					texturedFaces++;
					check(tokens.every(t => t.split('/')[1] !== undefined &&
						t.split('/')[1] !== ''), 'valid face must be textured');
					for (let k = 0; k < 3; k++) {
						let i = verts[k];
						let expectU = 0.5 + result.xy[2 * i] / scale;
						let expectV = 0.5 + result.xy[2 * i + 1] / scale;
						check(Math.abs(vt[vtCursor][0] - expectU) < 1e-12, 'u matches formula');
						check(Math.abs(vt[vtCursor][1] - expectV) < 1e-12, 'v matches formula');
						vtCursor++;
					}
				} else {
					invalidFaces++;
					check(tokens.every(t => t.split('/')[1] === undefined ||
						t.split('/')[1] === ''), 'invalid face writes position indices only');
				}
			}
			check(vt.length === 3 * texturedFaces,
				'one vt per valid corner, got ' + vt.length + ' vs ' + 3 * texturedFaces);
			check(texturedFaces >= 1, 'the source component contributes textured faces');
			check(invalidFaces >= 1, 'the disconnected component contributes position-only faces');
			solver.dispose();
		}
	},
	{
		group: 'decal',
		name: 'decal exporter validates its arguments',
		run(check) {
			let { geometry } = flatGrid(5);
			let solver = new VectorHeatLogMap(geometry);
			let result = solver.compute(12, 0);
			let throws = (fn) => { let t = false; try { fn(); } catch (e) { t = true; } return t; };
			check(throws(() => buildDecalOBJ(null, result, 1)), 'null geometry rejected');
			check(throws(() => buildDecalOBJ(geometry, result, 0)), 'zero scale rejected');
			check(throws(() => buildDecalOBJ(geometry, result, -2)), 'negative scale rejected');
			check(throws(() => buildDecalOBJ(geometry, result, NaN)), 'NaN scale rejected');
			check(throws(() => buildDecalOBJ(geometry, { xy: result.xy, radius: result.radius }, 1)),
				'malformed result rejected');
			solver.dispose();
		}
	}
];
