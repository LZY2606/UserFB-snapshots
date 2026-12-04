let path = require('path');
let fs = require('fs');
let ROOT = path.resolve(__dirname, '..');
let LA = require(path.join(ROOT, 'node/linear-algebra/linear-algebra.js'));
let Vector = LA.Vector;
let Mesh = require(path.join(ROOT, 'node/core/mesh.js'))[0];
let Geometry = require(path.join(ROOT, 'node/core/geometry.js'))[0];
let VectorHeatLogMap = require(path.join(ROOT, 'node/projects/geodesic-distance/vector-heat.js'));
let buildDecalOBJ = require(path.join(ROOT, 'node/projects/geodesic-distance/decal.js'));
let makeGrid = require(path.join(ROOT, 'task_support/grid.js'));

let wrapAngle = x => Math.abs(((x + Math.PI) % (2 * Math.PI) + 2 * Math.PI) % (2 * Math.PI) - Math.PI);

function buildMesh(soup) {
	let mesh = new Mesh();
	if (!mesh.build(soup)) throw new Error('mesh build failed');
	let geometry = new Geometry(mesh, soup.v, false);
	return { mesh, geometry };
}

function planarGrid(n) {
	return makeGrid(n, false);
}

// Open cylinder with a duplicated seam (i, nu are distinct boundary columns).
function cylinderSoup(nu, nv, radius = 1) {
	let v = [], f = [];
	let id = (i, j) => j * (nu + 1) + i;
	for (let j = 0; j <= nv; j++) {
		for (let i = 0; i <= nu; i++) {
			let theta = 2 * Math.PI * i / nu;
			let y = -1 + 2 * j / nv;
			v.push(new Vector(radius * Math.cos(theta), y, radius * Math.sin(theta)));
		}
	}
	for (let j = 0; j < nv; j++) {
		for (let i = 0; i < nu; i++) {
			f.push(id(i, j), id(i + 1, j + 1), id(i + 1, j));
			f.push(id(i, j), id(i, j + 1), id(i + 1, j + 1));
		}
	}
	return { v, f, nu, nv, radius };
}

// Planar mesh whose source fan has uneven sectors (interior vertices are
// jittered, so spoke lengths and face angles around the source are non-uniform).
function irregularFanSoup() {
	let n = 15, jitter = 0.2, v = [], f = [];
	let hash = (x, y) => {
		let a = Math.sin(x * 12.9898 + y * 78.233) * 43758.5453;
		return a - Math.floor(a);
	};
	for (let y = 0; y < n; y++) {
		for (let x = 0; x < n; x++) {
			let u = (x - (n - 1) / 2) / (n - 1);
			let w = (y - (n - 1) / 2) / (n - 1);
			if (x > 0 && x < n - 1) u += (hash(x, y) - 0.5) * jitter / (n - 1);
			if (y > 0 && y < n - 1) w += (hash(y, x + 7) - 0.5) * jitter / (n - 1);
			v.push(new Vector(u, w, 0));
		}
	}
	for (let y = 0; y < n - 1; y++) {
		for (let x = 0; x < n - 1; x++) {
			let i = y * n + x;
			f.push(i, i + 1, i + n + 1, i, i + n + 1, i + n);
		}
	}
	return { v, f, n };
}

let cases = [];

// ---------------------------------------------------------------------------
// connection: genuine connection Laplacian, parallel transport, gauge freedom
// ---------------------------------------------------------------------------
cases.push({
	group: 'connection',
	name: 'connection heat operator is gauge covariant on a dense mesh',
	run(check) {
		let soup = planarGrid(7);
		let { geometry } = buildMesh(soup);
		let N = geometry.mesh.vertices.length;
		let offsets = new Array(N);
		for (let i = 0; i < N; i++) offsets[i] = 0.6 * Math.sin(i * 1.7) + 0.3 * Math.cos(i * 0.9);
		let base = new VectorHeatLogMap(geometry);
		let gauged = new VectorHeatLogMap(geometry, { frameOffsets: offsets });
		let u = LA.ComplexDenseMatrix.zeros(N, 1);
		let up = LA.ComplexDenseMatrix.zeros(N, 1);
		for (let i = 0; i < N; i++) {
			let re = Math.sin(i * 1.3) + 0.4, im = Math.cos(i * 0.7) - 0.2;
			u.set(new LA.Complex(re, im), i);
			let ph = offsets[i], c = Math.cos(ph), s = Math.sin(ph);
			up.set(new LA.Complex(re * c + im * s, -re * s + im * c), i);
		}
		let a = base._heatMatrix.timesDense(u);
		let b = gauged._heatMatrix.timesDense(up);
		let maxResidual = 0;
		for (let i = 0; i < N; i++) {
			let ph = offsets[i], c = Math.cos(ph), s = Math.sin(ph);
			let gaRe = a.get(i).re * c + a.get(i).im * s;
			let gaIm = -a.get(i).re * s + a.get(i).im * c;
			maxResidual = Math.max(maxResidual, Math.hypot(gaRe - b.get(i).re, gaIm - b.get(i).im));
		}
		check(maxResidual < 1e-10, 'gauge covariance residual ' + maxResidual);
		base.dispose();
		gauged.dispose();
	}
});

cases.push({
	group: 'connection',
	name: 'global frame rotation plus matching source angle leaves xy unchanged',
	run(check) {
		let soup = planarGrid(15);
		let { mesh, geometry } = buildMesh(soup);
		let src = 7 * 15 + 7, phi = 0.9;
		let s0 = new VectorHeatLogMap(geometry);
		let r0 = s0.compute(src, 0.35);
		let s1 = new VectorHeatLogMap(geometry, { frameOffsets: new Array(mesh.vertices.length).fill(phi) });
		let r1 = s1.compute(src, 0.35 - phi);
		let maxd = 0;
		for (let i = 0; i < mesh.vertices.length; i++) {
			maxd = Math.max(maxd, Math.hypot(r0.xy[2 * i] - r1.xy[2 * i], r0.xy[2 * i + 1] - r1.xy[2 * i + 1]));
		}
		check(maxd < 1e-8, 'global basis change moved xy by ' + maxd);
		s0.dispose();
		s1.dispose();
	}
});

cases.push({
	group: 'connection',
	name: 'arbitrary per-vertex frame offsets are a pure gauge change',
	run(check) {
		let soup = planarGrid(11);
		let { mesh, geometry } = buildMesh(soup);
		let src = 5 * 11 + 5, N = mesh.vertices.length;
		let offsets = new Array(N);
		for (let i = 0; i < N; i++) offsets[i] = 0.5 * Math.sin(i * 2.3) + 0.2 * Math.cos(i * 1.1);
		let s0 = new VectorHeatLogMap(geometry);
		let r0 = s0.compute(src, 0.4);
		let s1 = new VectorHeatLogMap(geometry, { frameOffsets: offsets });
		let r1 = s1.compute(src, 0.4 - offsets[src]);
		let maxd = 0;
		for (let i = 0; i < N; i++) {
			maxd = Math.max(maxd, Math.hypot(r0.xy[2 * i] - r1.xy[2 * i], r0.xy[2 * i + 1] - r1.xy[2 * i + 1]));
		}
		check(maxd < 1e-7, 'per-vertex gauge moved xy by ' + maxd);
		check(Math.abs(r0.radius[src + 2] - r1.radius[src + 2]) < 1e-10, 'radius must be gauge invariant');
		s0.dispose();
		s1.dispose();
	}
});

cases.push({
	group: 'connection',
	name: 'increasing source angle rotates every xy by the opposite angle',
	run(check) {
		let soup = planarGrid(13);
		let { mesh, geometry } = buildMesh(soup);
		let src = 6 * 13 + 6, a = 0.7;
		let solver = new VectorHeatLogMap(geometry);
		let r0 = solver.compute(src, 0);
		let ra = solver.compute(src, a);
		let c = Math.cos(-a), s = Math.sin(-a), maxd = 0;
		for (let i = 0; i < mesh.vertices.length; i++) {
			if (i === src) continue;
			let ex = c * r0.xy[2 * i] - s * r0.xy[2 * i + 1];
			let ey = s * r0.xy[2 * i] + c * r0.xy[2 * i + 1];
			maxd = Math.max(maxd, Math.hypot(ex - ra.xy[2 * i], ey - ra.xy[2 * i + 1]));
			check(Math.abs(r0.radius[i] - ra.radius[i]) < 1e-10, 'radius must not depend on source angle');
		}
		check(maxd < 1e-8, 'source angle rotation mismatch ' + maxd);
		solver.dispose();
	}
});

cases.push({
	group: 'connection',
	name: 'horizontal field parallel transported around the cylinder keeps its bearing',
	run(check) {
		let soup = cylinderSoup(40, 20);
		let { mesh, geometry } = buildMesh(soup);
		let nu = soup.nu, nv = soup.nv;
		let si = Math.floor(nu / 2), sj = Math.floor(nv / 2);
		let src = sj * (nu + 1) + si;
		let solver = new VectorHeatLogMap(geometry);
		let result = solver.compute(src, 0);
		// On the developable cylinder the log map must agree with the analytic
		// unrolling up to the single source-frame rotation, recovered at the
		// source so the check is independent of any arbitrary local phase.
		let nSrc = soup.v[src].unit();
		let eTheta = new Vector(-Math.sin(2 * Math.PI * si / nu), 0, Math.cos(2 * Math.PI * si / nu));
		let f2 = nSrc.cross(eTheta);
		let frameAngle = Math.atan2(solver._e1[src].dot(f2), solver._e1[src].dot(eTheta));
		let maxAng = 0, samples = 0;
		for (let i = 0; i < mesh.vertices.length; i++) {
			let ii = i % (nu + 1), jj = Math.floor(i / (nu + 1));
			if (ii < 4 || ii > nu - 4 || jj < 4 || jj > nv - 4) continue;
			if (Math.abs(ii - si) + Math.abs(jj - sj) < 6) continue;
			check(result.valid[i] === 1, 'cylinder interior point must be valid');
			let bu = 2 * Math.PI * (ii - si) / nu, bv = -2 * (jj - sj) / nv;
			let exact = Math.atan2(bv, bu) - frameAngle;
			let got = Math.atan2(result.xy[2 * i + 1], result.xy[2 * i]);
			maxAng = Math.max(maxAng, wrapAngle(got - exact));
			samples++;
		}
		check(samples > 50, 'not enough cylinder samples: ' + samples);
		check(maxAng < 0.1, 'cylinder holonomy bearing error ' + maxAng);
		solver.dispose();
	}
});

cases.push({
	group: 'connection',
	name: 'factorizations are reused and solves accumulate per query',
	run(check) {
		let soup = planarGrid(11);
		let { geometry } = buildMesh(soup);
		let solver = new VectorHeatLogMap(geometry);
		check(solver.stats().factorizations === 0, 'no factorization before first query');
		check(solver.stats().solves === 0, 'no solves before first query');
		solver.compute(20);
		check(solver.stats().factorizations === 2, 'two operators factorized on first query');
		check(solver.stats().solves === 3, 'three solves per query');
		solver.compute(40, 0.5);
		solver.compute(60, -0.2);
		check(solver.stats().factorizations === 2, 'factorization must be reused');
		check(solver.stats().solves === 9, 'nine solves after three queries');
		solver.dispose();
	}
});

cases.push({
	group: 'connection',
	name: 'two interleaved solvers stay independent and dispose is local',
	run(check) {
		let soup = planarGrid(9);
		let { geometry } = buildMesh(soup);
		let s1 = new VectorHeatLogMap(geometry, { timeScale: 1.4 });
		let s2 = new VectorHeatLogMap(geometry, { timeScale: 0.8 });
		s1.compute(10);
		s2.compute(20);
		s1.compute(30);
		s2.compute(40);
		check(s1.stats().factorizations === 2 && s2.stats().factorizations === 2, 'each solver factors once');
		check(s1.stats().solves === 6 && s2.stats().solves === 6, 'each solver counts its own solves');
		s1.dispose();
		let threw = false;
		try { s1.compute(10); } catch (e) { threw = true; }
		check(threw, 'disposed solver must reject queries');
		let stillWorks = s2.compute(50);
		check(stillWorks.valid[50] === 1, 'disposing one solver must not break another');
		s2.dispose();
	}
});

// ---------------------------------------------------------------------------
// coordinates: log coordinates, distance, symmetry, scaling, components
// ---------------------------------------------------------------------------
cases.push({
	group: 'coordinates',
	name: 'flat 33x33 grid log map matches the analytic planar chart within 8%',
	run(check) {
		let n = 33, soup = planarGrid(n);
		let { mesh, geometry } = buildMesh(soup);
		let src = 16 * n + 16;
		let solver = new VectorHeatLogMap(geometry);
		let result = solver.compute(src);
		check(result.xy instanceof Float64Array && result.xy.length === 2 * mesh.vertices.length, 'xy typing');
		check(result.radius instanceof Float64Array && result.radius.length === mesh.vertices.length, 'radius typing');
		check(result.valid instanceof Uint8Array && result.valid.length === mesh.vertices.length, 'valid typing');
		check(result.xy[2 * src] === 0 && result.xy[2 * src + 1] === 0, 'source xy is zero');
		check(result.radius[src] === 0 && result.valid[src] === 1, 'source radius/valid');
		let gx = i => i % n, gy = i => Math.floor(i / n), h = 1 / (n - 1);
		let frameAngle = Math.atan2(solver._e1[src].y, solver._e1[src].x);
		let c = Math.cos(-frameAngle), s = Math.sin(-frameAngle), diameter = Math.SQRT2;
		let maxRel = 0, counted = 0;
		for (let i = 0; i < mesh.vertices.length; i++) {
			let dx = gx(i) - gx(src), dy = gy(i) - gy(src);
			let edgeDist = Math.abs(dx) + Math.abs(dy);
			let boundary = Math.min(gx(i), n - 1 - gx(i), gy(i), n - 1 - gy(i));
			if (edgeDist < 6 || boundary < 4) continue;
			check(result.valid[i] === 1, 'qualified interior point must be valid');
			let ex = (dx * h) * c - (dy * h) * s;
			let ey = (dx * h) * s + (dy * h) * c;
			let err = Math.hypot(result.xy[2 * i] - ex, result.xy[2 * i + 1] - ey);
			maxRel = Math.max(maxRel, err / diameter);
			counted++;
			check(Number.isFinite(result.xy[2 * i]) && Number.isFinite(result.xy[2 * i + 1]), 'no NaN coordinates');
		}
		check(counted >= 100, 'expected many qualifying points, got ' + counted);
		check(maxRel <= 0.08, 'planar xy error ' + maxRel + ' exceeds 8% of diameter');
		solver.dispose();
	}
});

cases.push({
	group: 'coordinates',
	name: 'cylinder unrolling matches analytic developable coordinates within 8%',
	run(check) {
		let soup = cylinderSoup(40, 24);
		let { mesh, geometry } = buildMesh(soup);
		let nu = soup.nu, nv = soup.nv;
		let si = Math.floor(nu / 2), sj = Math.floor(nv / 2);
		let src = sj * (nu + 1) + si;
		let solver = new VectorHeatLogMap(geometry);
		let result = solver.compute(src);
		let nSrc = soup.v[src].unit();
		let eTheta = new Vector(-Math.sin(2 * Math.PI * si / nu), 0, Math.cos(2 * Math.PI * si / nu));
		let f2 = nSrc.cross(eTheta);
		let frameAngle = Math.atan2(solver._e1[src].dot(f2), solver._e1[src].dot(eTheta));
		let c = Math.cos(-frameAngle), s = Math.sin(-frameAngle);
		let diameter = Math.hypot(2 * Math.PI, 2), maxRel = 0, counted = 0;
		for (let i = 0; i < mesh.vertices.length; i++) {
			let ii = i % (nu + 1), jj = Math.floor(i / (nu + 1));
			let edgeDist = Math.abs(ii - si) + Math.abs(jj - sj);
			if (ii < 4 || ii > nu - 4 || jj < 4 || jj > nv - 4 || edgeDist < 6) continue;
			check(result.valid[i] === 1, 'cylinder qualified point valid');
			let bu = 2 * Math.PI * (ii - si) / nu, bv = -2 * (jj - sj) / nv;
			let ex = bu * c - bv * s, ey = bu * s + bv * c;
			let err = Math.hypot(result.xy[2 * i] - ex, result.xy[2 * i + 1] - ey);
			maxRel = Math.max(maxRel, err / diameter);
			counted++;
		}
		check(counted >= 100, 'enough cylinder points: ' + counted);
		check(maxRel <= 0.08, 'cylinder xy error ' + maxRel + ' exceeds 8%');
		solver.dispose();
	}
});

cases.push({
	group: 'coordinates',
	name: 'radial construction is unbiased on a non-uniform source fan',
	run(check) {
		let soup = irregularFanSoup();
		let { mesh, geometry } = buildMesh(soup);
		let n = soup.n, src = 7 * n + 7;
		let solver = new VectorHeatLogMap(geometry);
		let result = solver.compute(src);
		let frameAngle = Math.atan2(solver._e1[src].y, solver._e1[src].x);
		let bearingAt = i => Math.atan2(result.xy[2 * i + 1], result.xy[2 * i]);
		let trueBearingAt = i => {
			let dx = soup.v[i].x - soup.v[src].x, dy = soup.v[i].y - soup.v[src].y;
			return Math.atan2(dy, dx) - frameAngle;
		};
		let angularError = (a, b) => wrapAngle(a - b);

		// The source fan is genuinely non-uniform: incident face angles are not
		// all equal and spoke lengths differ.
		let incidentAngles = [], spokeLengths = [];
		for (let h of mesh.vertices[src].adjacentHalfedges()) {
			if (!h.onBoundary) incidentAngles.push(geometry.angle(h.next.corner));
			spokeLengths.push(soup.v[h.twin.vertex.index].minus(soup.v[src]).norm());
		}
		check(Math.max(...incidentAngles) - Math.min(...incidentAngles) > 0.05, 'fan angles are non-uniform');
		check(Math.max(...spokeLengths) / Math.min(...spokeLengths) > 1.05, 'fan spokes are non-uniform');

		// Every immediate source-ring neighbor recovers its true polar bearing.
		// This is the direct property of the face-angle (cot) radial initial
		// value: a fan dense on one side cannot bias the reconstructed direction.
		let ringError = 0;
		for (let j of solver._neigh[src]) {
			ringError = Math.max(ringError, angularError(bearingAt(j), trueBearingAt(j)));
		}
		check(ringError < 0.15, 'source-ring bearing bias ' + ringError);

		// Mirror neighbors about the +bearing axis keep opposite, equal bearings.
		let maxBearing = 0, checked = 0;
		for (let i = 0; i < mesh.vertices.length; i++) {
			let dx = soup.v[i].x - soup.v[src].x, dy = soup.v[i].y - soup.v[src].y;
			if (Math.hypot(dx, dy) < 0.3) continue;
			maxBearing = Math.max(maxBearing, angularError(bearingAt(i), trueBearingAt(i)));
			checked++;
		}
		check(checked > 20, 'enough fan samples: ' + checked);
		check(maxBearing < 0.3, 'far-field bearing bias ' + maxBearing);
		solver.dispose();
	}
});

cases.push({
	group: 'coordinates',
	name: 'A to B to A reproduces identical log coordinates',
	run(check) {
		let soup = planarGrid(15);
		let { mesh, geometry } = buildMesh(soup);
		let A = 7 * 15 + 7, B = 10 * 15 + 9;
		let solver = new VectorHeatLogMap(geometry);
		let rA1 = solver.compute(A);
		solver.compute(B, 0.3);
		let rA2 = solver.compute(A);
		for (let i = 0; i < 2 * mesh.vertices.length; i++) {
			check(rA1.xy[i] === rA2.xy[i], 'repeat query must be deterministic at index ' + i);
		}
		check(solver.stats().factorizations === 2, 'repeated sources reuse factorization');
		solver.dispose();
	}
});

cases.push({
	group: 'coordinates',
	name: 'uniform scaling enlarges xy and radius by the same factor',
	run(check) {
		let base = planarGrid(11), k = 2.5;
		let scaled = { v: base.v.map(p => p.times(k)), f: base.f.slice() };
		let b0 = buildMesh(base), b1 = buildMesh(scaled);
		let src = 5 * 11 + 5;
		let s0 = new VectorHeatLogMap(b0.geometry).compute(src);
		let s1 = new VectorHeatLogMap(b1.geometry).compute(src);
		let maxRatioErr = 0;
		for (let i = 0; i < base.v.length; i++) {
			if (i === src) continue;
			let r0 = s0.radius[i], r1 = s1.radius[i];
			maxRatioErr = Math.max(maxRatioErr, Math.abs(r1 / r0 - k));
			let xy0 = Math.hypot(s0.xy[2 * i], s0.xy[2 * i + 1]);
			let xy1 = Math.hypot(s1.xy[2 * i], s1.xy[2 * i + 1]);
			check(Math.abs(xy1 / xy0 - k) < 1e-8, 'xy magnitude must scale by k');
		}
		check(maxRatioErr < 1e-8, 'radius scaling error ' + maxRatioErr);
	}
});

cases.push({
	group: 'coordinates',
	name: 'rigid body transformation leaves log coordinates unchanged',
	run(check) {
		let base = planarGrid(11);
		let rotated = {
			v: base.v.map(p => new Vector(
				p.x + 3,
				p.y * Math.cos(0.4) - p.z * Math.sin(0.4) - 2,
				p.y * Math.sin(0.4) + p.z * Math.cos(0.4) + 1)),
			f: base.f.slice()
		};
		let b0 = buildMesh(base), b1 = buildMesh(rotated);
		let src = 5 * 11 + 5;
		let s0 = new VectorHeatLogMap(b0.geometry).compute(src);
		let s1 = new VectorHeatLogMap(b1.geometry).compute(src);
		let maxd = 0;
		for (let i = 0; i < base.v.length; i++) {
			maxd = Math.max(maxd, Math.hypot(s0.xy[2 * i] - s1.xy[2 * i], s0.xy[2 * i + 1] - s1.xy[2 * i + 1]));
		}
		check(maxd < 1e-8, 'rigid transform changed xy by ' + maxd);
	}
});

cases.push({
	group: 'coordinates',
	name: 'unreachable component is Infinity radius, zero xy and invalid',
	run(check) {
		function patch(n, ox, oy) {
			let v = [], f = [];
			for (let y = 0; y < n; y++) for (let x = 0; x < n; x++) v.push(new Vector(ox + x / (n - 1), oy + y / (n - 1), 0));
			for (let y = 0; y < n - 1; y++) for (let x = 0; x < n - 1; x++) {
				let i = y * n + x;
				f.push(i, i + 1, i + n + 1, i, i + n + 1, i + n);
			}
			return { v, f };
		}
		let a = patch(7, 0, 0), b = patch(7, 5, 5), off = a.v.length;
		let soup = { v: a.v.concat(b.v), f: a.f.concat(b.f.map(x => x + off)) };
		let { mesh, geometry } = buildMesh(soup);
		let src = 3 * 7 + 3;
		let solver = new VectorHeatLogMap(geometry);
		let result = solver.compute(src);
		for (let i = 0; i < off; i++) check(result.valid[i] === 1, 'source component reachable');
		for (let i = off; i < mesh.vertices.length; i++) {
			check(result.valid[i] === 0, 'disconnected vertex invalid');
			check(result.radius[i] === Infinity, 'disconnected radius is Infinity');
			check(result.xy[2 * i] === 0 && result.xy[2 * i + 1] === 0, 'disconnected xy is zero');
		}
		let anyNaN = false;
		for (let i = 0; i < result.xy.length; i++) if (Number.isNaN(result.xy[i])) anyNaN = true;
		check(!anyNaN, 'NaN must never be published');
		solver.dispose();
	}
});

cases.push({
	group: 'coordinates',
	name: 'invalid sources, angles and configuration throw without overwriting results',
	run(check) {
		let soup = planarGrid(9);
		let { geometry } = buildMesh(soup);
		let solver = new VectorHeatLogMap(geometry);
		let good = solver.compute(40);
		function throws(fn) {
			try { fn(); return false; } catch (e) { return true; }
		}
		check(throws(() => solver.compute(-1)), 'negative source throws');
		check(throws(() => solver.compute(9999)), 'out of range source throws');
		check(throws(() => solver.compute(40, NaN)), 'NaN angle throws');
		check(throws(() => new VectorHeatLogMap(geometry, { timeScale: -1 })), 'negative timeScale throws');
		check(throws(() => new VectorHeatLogMap(geometry, { timeScale: Infinity })), 'infinite timeScale throws');
		check(throws(() => new VectorHeatLogMap(geometry, { frameOffsets: [0, 1] })), 'wrong offset length throws');
		check(throws(() => new VectorHeatLogMap(null)), 'null geometry throws');
		// Last successful result object is untouched (it is an independent typed array).
		let stillGood = solver.compute(40);
		check(stillGood.valid[40] === 1 && good.radius[40] === 0, 'prior success preserved');
		solver.dispose();
		check(throws(() => solver.compute(40)), 'query after dispose throws');
	}
});

// ---------------------------------------------------------------------------
// decal: real OBJ text, UV values, indices and invalid-corner rules
// ---------------------------------------------------------------------------
function parseOBJ(text) {
	let positions = [], tex = [], faces = [];
	for (let line of text.split('\n')) {
		let t = line.trim().split(/\s+/);
		if (t[0] === 'v') positions.push(t.slice(1, 4).map(Number));
		else if (t[0] === 'vt') tex.push(t.slice(1, 3).map(Number));
		else if (t[0] === 'f') faces.push(t.slice(1).map(tok => tok.split('/').map(x => (x === '' ? null : parseInt(x, 10)))));
	}
	return { positions, tex, faces };
}

cases.push({
	group: 'decal',
	name: 'OBJ uv equal (0.5,0.5)+xy/scale with distinct per-corner vt indices',
	run(check) {
		let soup = planarGrid(11);
		let { mesh, geometry } = buildMesh(soup);
		let src = 5 * 11 + 5, scale = 1.5;
		let solver = new VectorHeatLogMap(geometry);
		let result = solver.compute(src);
		let obj = buildDecalOBJ(geometry, result, scale);
		let parsed = parseOBJ(obj);
		check(parsed.positions.length === mesh.vertices.length, 'one position per vertex');
		let faceIndex = 0;
		for (let face of mesh.faces) {
			let verts = [...face.adjacentVertices()].map(v => v.index);
			let tokens = parsed.faces[faceIndex++];
			check(tokens.length === 3, 'triangle face');
			let vtIds = tokens.map(tok => tok[1]);
			check(vtIds.every(id => Number.isInteger(id) && id >= 1 && id <= parsed.tex.length), 'vt indices in range');
			check(new Set(vtIds).size === 3, 'every corner gets its own vt index');
			tokens.forEach((tok, k) => {
				check(tok[0] === verts[k] + 1, 'position index preserves face winding at corner ' + k);
				let uv = parsed.tex[tok[1] - 1];
				let expectedU = 0.5 + result.xy[2 * verts[k]] / scale;
				let expectedV = 0.5 + result.xy[2 * verts[k] + 1] / scale;
				check(Math.abs(uv[0] - expectedU) < 1e-12 && Math.abs(uv[1] - expectedV) < 1e-12, 'real uv value matches formula');
			});
		}
		check(parsed.tex.length === 3 * mesh.faces.length, 'three vt per fully valid face');
		solver.dispose();
	}
});

cases.push({
	group: 'decal',
	name: 'faces touching invalid corners are position-only and never invent uv',
	run(check) {
		function patch(n, ox, oy) {
			let v = [], f = [];
			for (let y = 0; y < n; y++) for (let x = 0; x < n; x++) v.push(new Vector(ox + x, oy + y, 0));
			for (let y = 0; y < n - 1; y++) for (let x = 0; x < n - 1; x++) {
				let i = y * n + x;
				f.push(i, i + 1, i + n + 1, i, i + n + 1, i + n);
			}
			return { v, f };
		}
		let a = patch(6, 0, 0), b = patch(4, 9, 9), off = a.v.length;
		let soup = { v: a.v.concat(b.v), f: a.f.concat(b.f.map(x => x + off)) };
		let { mesh, geometry } = buildMesh(soup);
		let src = 3 * 6 + 3;
		let solver = new VectorHeatLogMap(geometry);
		let result = solver.compute(src);
		let obj = buildDecalOBJ(geometry, result, 2);
		let parsed = parseOBJ(obj);
		let textured = 0, plain = 0;
		for (let tokens of parsed.faces) {
			let hasUV = tokens.some(tok => tok[1] !== null && tok[1] !== undefined);
			if (hasUV) {
				textured++;
				check(tokens.every(tok => tok[1] !== null && tok[1] !== undefined), 'textured face has three uv');
			} else {
				plain++;
				check(tokens.every(tok => tok[1] === null || tok[1] === undefined), 'invalid face writes positions only');
			}
		}
		check(plain > 0, 'disconnected component produced position-only faces');
		check(textured > 0, 'reachable component produced textured faces');
		check(textured + plain === mesh.faces.length, 'every face emitted exactly once');
		solver.dispose();
	}
});

cases.push({
	group: 'decal',
	name: 'generated example OBJ on disk is readable and internally consistent',
	run(check) {
		// Self-contained: build a curved two-component soup in memory and export it.
		// If the pipeline's own .task-build/decal.obj exists, validate that as well.
		function patch(n, ox, oy) {
			let v = [], f = [];
			for (let y = 0; y < n; y++) for (let x = 0; x < n; x++) v.push(new Vector(ox + x, oy + y, 0));
			for (let y = 0; y < n - 1; y++) for (let x = 0; x < n - 1; x++) {
				let i = y * n + x;
				f.push(i, i + 1, i + n + 1, i, i + n + 1, i + n);
			}
			return { v, f };
		}
		let a = patch(6, 0, 0), b = patch(4, 9, 9), off = a.v.length;
		let soup = { v: a.v.concat(b.v), f: a.f.concat(b.f.map(x => x + off)) };
		let { mesh, geometry } = buildMesh(soup);
		let solver = new VectorHeatLogMap(geometry);
		let result = solver.compute(3 * 6 + 3);
		let text = buildDecalOBJ(geometry, result, 2);

		let candidates = [text];
		let objPath = path.resolve(ROOT, '.task-build/decal.obj');
		if (fs.existsSync(objPath)) candidates.push(fs.readFileSync(objPath, 'utf8'));

		for (let text of candidates) {
			let parsed = parseOBJ(text);
			check(parsed.positions.length >= 3, 'OBJ has positions');
			check(parsed.tex.length >= 3, 'OBJ has texture coordinates');
			check(parsed.faces.length >= 1, 'OBJ has faces');
			let hasTextured = false, hasPlain = false;
			for (let tokens of parsed.faces) {
				let nUV = tokens.filter(tok => tok[1] !== null && tok[1] !== undefined).length;
				check(nUV === 0 || nUV === 3, 'face is either fully textured or position only');
				if (nUV === 3) hasTextured = true; else hasPlain = true;
				for (let tok of tokens) check(tok[0] >= 1 && tok[0] <= parsed.positions.length, 'position index bounded');
			}
			check(hasTextured, 'contains a textured face');
			check(hasPlain, 'contains a position-only face from the disconnected patch');
			for (let uv of parsed.tex) check(Number.isFinite(uv[0]) && Number.isFinite(uv[1]), 'all uv finite');
		}
		solver.dispose();
	}
});

cases.push({
	group: 'decal',
	name: 'exporter rejects bad scale and mismatched results',
	run(check) {
		let soup = planarGrid(7);
		let { geometry } = buildMesh(soup);
		let solver = new VectorHeatLogMap(geometry);
		let result = solver.compute(20);
		function throws(fn) {
			try { fn(); return false; } catch (e) { return true; }
		}
		check(throws(() => buildDecalOBJ(geometry, result, 0)), 'zero scale throws');
		check(throws(() => buildDecalOBJ(geometry, result, -2)), 'negative scale throws');
		check(throws(() => buildDecalOBJ(geometry, result, NaN)), 'NaN scale throws');
		check(throws(() => buildDecalOBJ(geometry, { xy: new Float64Array(2), valid: new Uint8Array(1) }, 1)), 'mismatched result throws');
		check(throws(() => buildDecalOBJ(null, result, 1)), 'null geometry throws');
		solver.dispose();
	}
});

module.exports = cases;
