import { test } from 'node:test';
import { check } from './taskcheck.mjs';
import api from '../index.js';

const EPS = 1e-8;

//Re-read a mesh from its primitives: verify unique vertex indices per
//coordinate, well formed material pairs and recompute face normals.
function readMesh(result) {
  check(Array.isArray(result.vertices) && Array.isArray(result.faces),
    'mesh exposes vertices and faces');
  const byCoord = new Map();
  result.vertices.forEach((v, i) => {
    check(v.length === 3 && v.every(Number.isFinite), 'vertex has finite 3d coordinates');
    const key = v.map((c) => Math.round(c / EPS)).join(',');
    check(!byCoord.has(key), 'same grid point must reuse the same vertex index');
    byCoord.set(key, i);
  });
  const used = new Set();
  const faces = result.faces.map((f) => {
    check(f.indices.length === 3 && new Set(f.indices).size === 3,
      'face is a nondegenerate triangle of indices');
    check(f.materials.length === 2 && f.materials[0] < f.materials[1],
      'face carries an ordered pair of distinct materials');
    check(f.materials.every((m) => Number.isInteger(m) && m >= 0),
      'material ids are zero based indices');
    const [a, b, c] = f.indices.map((i) => {
      check(Number.isInteger(i) && i >= 0 && i < result.vertices.length,
        'face index within vertex range');
      used.add(i);
      return result.vertices[i];
    });
    const u = b.map((v, i) => v - a[i]);
    const w = c.map((v, i) => v - a[i]);
    const n = [
      u[1] * w[2] - u[2] * w[1],
      u[2] * w[0] - u[0] * w[2],
      u[0] * w[1] - u[1] * w[0],
    ];
    const len = Math.hypot(...n);
    check(len > EPS, 'zero area pieces are removed');
    return { f, n, len };
  });
  check(used.size === result.vertices.length, 'every vertex is referenced by a face');
  return faces;
}

//Collect the vertices lying on a triple junction line and the set of
//material pairs of the faces referencing each of them.
function junctionMap(result, faces, onLine) {
  const junction = new Map();
  for (const { f } of faces) {
    for (const i of f.indices) {
      const p = result.vertices[i];
      if (!onLine(p)) continue;
      if (!junction.has(i)) junction.set(i, { p, pairs: new Set() });
      junction.get(i).pairs.add(f.materials.join(','));
    }
  }
  return junction;
}

test('junctionPlanes', () => {
  //Affine scores: the pairwise equal-score planes and the triple
  //junction line x = y = 1/2 are computable by hand.
  const dims = [3, 3, 3];
  const bounds = [[0, 0, 0], [3, 3, 3]];
  const result = api.materialInterfaces(dims, (x, y) => [x - 0.5, y - 0.5, 0], bounds);
  const faces = readMesh(result);
  check(faces.length > 0, 'interfaces are emitted');

  const pairs = new Set(faces.map(({ f }) => f.materials.join(',')));
  check(pairs.has('0,1') && pairs.has('0,2') && pairs.has('1,2') && pairs.size === 3,
    'all three material pairs meet');

  for (const { f, n } of faces) {
    const pts = f.indices.map((i) => result.vertices[i]);
    const [lo, hi] = f.materials;
    if (lo === 0 && hi === 1) {
      //plane x = y on the side where both beat material 2
      for (const p of pts) {
        check(Math.abs(p[0] - p[1]) < EPS, 'pair 0|1 lies on the plane x=y');
        check(p[0] > 0.5 - 1e-6, 'pair 0|1 only where both reach the maximum');
      }
      check(n[0] < 0 && n[1] > 0 && Math.abs(n[0] + n[1]) < EPS * n[1] + 1e-8,
        'pair 0|1 normal points from material 0 into material 1');
    } else if (lo === 0 && hi === 2) {
      for (const p of pts) {
        check(Math.abs(p[0] - 0.5) < EPS, 'pair 0|2 lies on the plane x=1/2');
        check(p[1] < 0.5 + 1e-6, 'pair 0|2 only where both reach the maximum');
      }
      check(n[0] < 0 && Math.abs(n[1]) < EPS && Math.abs(n[2]) < EPS,
        'pair 0|2 normal points from material 0 into material 2');
    } else {
      check(lo === 1 && hi === 2, 'unexpected material pair');
      for (const p of pts) {
        check(Math.abs(p[1] - 0.5) < EPS, 'pair 1|2 lies on the plane y=1/2');
        check(p[0] < 0.5 + 1e-6, 'pair 1|2 only where both reach the maximum');
      }
      check(n[1] < 0 && Math.abs(n[0]) < EPS && Math.abs(n[2]) < EPS,
        'pair 1|2 normal points from material 1 into material 2');
    }
  }

  //The triple junction line is stitched: each of its vertices is
  //shared by faces of all three material pairs.
  const junction = junctionMap(result, faces,
    (p) => Math.abs(p[0] - 0.5) < EPS && Math.abs(p[1] - 0.5) < EPS);
  check(junction.size >= 2, 'junction line carries mesh vertices');
  for (const { pairs: pj } of junction.values()) {
    check(pj.size === 3, 'junction vertex shared by all three material pairs');
  }
});

test('crossCell', () => {
  //The same triple junction line, now crossing several voxel layers.
  const dims = [4, 4, 4];
  const bounds = [[0, 0, 0], [4, 4, 4]];
  const result = api.materialInterfaces(dims, (x, y) => [x - 0.5, y - 0.5, 0], bounds);
  const faces = readMesh(result);
  check(faces.length > 0, 'interfaces are emitted');

  const junction = junctionMap(result, faces,
    (p) => Math.abs(p[0] - 0.5) < EPS && Math.abs(p[1] - 0.5) < EPS);
  const zs = [...junction.values()].map((j) => j.p[2]).sort((a, b) => a - b);
  check(junction.size >= 3, 'junction line crosses several cells');
  check(zs[0] < 1 && zs[zs.length - 1] > 2, 'junction vertices span multiple voxel layers');

  for (const { pairs } of junction.values()) {
    check(pairs.size === 3, 'junction vertex shared by all three material pairs');
  }

  //Interior junction vertices are reached from both sides along the
  //line, i.e. adjacent cells reference the same vertex index.
  let interior = 0;
  for (const [i, { p }] of junction) {
    if (p[2] < 0.1 || p[2] > 2.9) continue;
    ++interior;
    let below = false;
    let above = false;
    for (const { f } of faces) {
      if (!f.indices.includes(i)) continue;
      for (const j of f.indices) {
        if (result.vertices[j][2] < p[2] - EPS) below = true;
        if (result.vertices[j][2] > p[2] + EPS) above = true;
      }
    }
    check(below && above, 'junction vertex stitches faces across the cell boundary');
  }
  check(interior >= 2, 'junction line has interior vertices inside the grid');
});

test('tiePolicy', () => {
  const dims = [3, 3, 3];
  const bounds = [[0, 0, 0], [3, 3, 3]];

  //Constant tie for the highest score: nobody owns the tie plane, so
  //no interface is formed at all.
  const tied = api.materialInterfaces(dims, () => [1, 1, 0], bounds);
  check(tied.faces.length === 0, 'constant tied maximum forms no interface');
  check(tied.vertices.length === 0, 'constant tied maximum emits no vertices');
  const allTied = api.materialInterfaces(dims, () => [2, 2, 2], bounds);
  check(allTied.faces.length === 0, 'three-way constant tie forms no interface');

  //Material 1 equals material 0 everywhere but never owns volume:
  //only the 0|2 interface exists, labelled with the smaller index.
  const shadow = api.materialInterfaces(dims, (x) => [x - 0.5, x - 0.5, 0], bounds);
  const shadowFaces = readMesh(shadow);
  check(shadowFaces.length > 0, 'dominant pair still forms an interface');
  for (const { f, n } of shadowFaces) {
    check(f.materials[0] === 0 && f.materials[1] === 2,
      'material without owned volume never labels a face');
    check(n[0] < 0 && Math.abs(n[1]) < EPS && Math.abs(n[2]) < EPS,
      'normal points from material 0 into material 2');
    for (const i of f.indices) {
      check(Math.abs(shadow.vertices[i][0] - 0.5) < EPS, 'interface lies on x=1/2');
    }
  }

  //An interface plane passing exactly through original voxel
  //vertices: the plane x = 1 contains grid points.
  const through = api.materialInterfaces(dims, (x) => [x - 1, 1 - x], bounds);
  const throughFaces = readMesh(through);
  check(throughFaces.length > 0, 'interface through grid vertices is emitted');
  let area = 0;
  let sawGridVertex = false;
  for (const { f, n, len } of throughFaces) {
    check(f.materials[0] === 0 && f.materials[1] === 1, 'two-material pair');
    check(n[0] < 0 && Math.abs(n[1]) < EPS && Math.abs(n[2]) < EPS,
      'normal points from material 0 into material 1');
    area += len / 2;
    for (const i of f.indices) {
      const p = through.vertices[i];
      check(Math.abs(p[0] - 1) < EPS, 'interface lies on the plane x=1');
      if (Math.abs(p[1] - 1) < EPS && Math.abs(p[2] - 1) < EPS) sawGridVertex = true;
    }
  }
  check(Math.abs(area - 4) < 1e-6, 'interface area matches the hand computed value');
  check(sawGridVertex, 'interface reuses the original voxel vertex');
});
