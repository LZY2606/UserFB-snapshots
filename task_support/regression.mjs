import { test } from 'node:test';
import { check } from './taskcheck.mjs';
import api from '../index.js';

const EPS = 1e-8;

// Re-read a mesh through its faces/indices/vertices and check the basic
// invariants: unique coordinates, unique indices per position, in-range
// indices, non-degenerate triangles and ordered material labels.
function readMesh(mesh, materialCount) {
  const coordinateIndex = new Map();
  mesh.vertices.forEach((v, i) => {
    check(v.length === 3, 'vertex has three coordinates');
    check(v.every(Number.isFinite), 'vertex coordinates are finite');
    const key = v.map((c) => Math.round(c / EPS)).join(',');
    check(!coordinateIndex.has(key), 'vertex coordinates are unique');
    coordinateIndex.set(key, i);
  });

  const used = new Set();
  const triangles = [];
  for (const f of mesh.faces) {
    check(Array.isArray(f.indices) && f.indices.length === 3, 'face has three indices');
    check(new Set(f.indices).size === 3, 'face indices are distinct');
    check(Array.isArray(f.materials) && f.materials.length === 2, 'face carries a material pair');
    check(f.materials[0] < f.materials[1], 'material pair is ordered low to high');
    check(f.materials[1] < materialCount, 'material index is in range');
    for (const i of f.indices) {
      check(Number.isInteger(i) && i >= 0 && i < mesh.vertices.length, 'index references a vertex');
      used.add(i);
    }
    const [p, q, r] = f.indices.map((i) => mesh.vertices[i]);
    const u = q.map((c, k) => c - p[k]);
    const v = r.map((c, k) => c - p[k]);
    const n = [
      u[1] * v[2] - u[2] * v[1],
      u[2] * v[0] - u[0] * v[2],
      u[0] * v[1] - u[1] * v[0]
    ];
    check(Math.hypot(n[0], n[1], n[2]) > EPS, 'triangle has nonzero area');
    triangles.push({ face: f, p, q, r, normal: n });
  }
  check(used.size === mesh.vertices.length, 'every vertex is referenced by a face');
  return { coordinateIndex, triangles, used };
}

function normalized(n) {
  const l = Math.hypot(n[0], n[1], n[2]);
  return [n[0] / l, n[1] / l, n[2] / l];
}

function dot(a, b) {
  return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

function triangleArea(t) {
  return Math.hypot(t.normal[0], t.normal[1], t.normal[2]) / 2;
}

// Affine scores s0 = x - 1.5, s1 = y - 1.5, s2 = 0 on a unit-scale grid.
// Hand-computed equality planes:
//   s0 = s1  ->  x = y            (material pair 0,1)
//   s0 = s2  ->  x = 1.5          (material pair 0,2)
//   s1 = s2  ->  y = 1.5          (material pair 1,2)
// The three planes meet on the junction line x = y = 1.5, which runs
// through several voxels along z.  The normals (low material -> high
// material) follow -grad(s[low] - s[high]):
//   (0,1): (-1, 1, 0)/sqrt(2), (0,2): (-1, 0, 0), (1,2): (0, -1, 0)
test('junctionPlanes', () => {
  const dims = [4, 4, 4];
  const bounds = [[0, 0, 0], [4, 4, 4]];
  const scores = (x, y) => [x - 1.5, y - 1.5, 0];
  const mesh = api.materialInterfaces(dims, scores, bounds);
  const { triangles } = readMesh(mesh, 3);

  const expectedNormal = {
    '0,1': normalized([-1, 1, 0]),
    '0,2': [-1, 0, 0],
    '1,2': [0, -1, 0]
  };
  const pairSeen = new Set();
  const junctionOwners = new Map();

  for (const t of triangles) {
    const key = t.face.materials.join(',');
    pairSeen.add(key);
    for (const v of [t.p, t.q, t.r]) {
      if (key === '0,1') check(Math.abs(v[0] - v[1]) <= EPS, 'vertex lies on plane x=y');
      if (key === '0,2') check(Math.abs(v[0] - 1.5) <= EPS, 'vertex lies on plane x=1.5');
      if (key === '1,2') check(Math.abs(v[1] - 1.5) <= EPS, 'vertex lies on plane y=1.5');
      // A vertex of any pair face must keep both pair materials maximal.
      const s = scores(v[0], v[1], v[2]);
      check(Math.abs(s[t.face.materials[0]] - s[t.face.materials[1]]) <= EPS,
        'pair scores are equal at the interface');
      check(s.every((value) => value <= s[t.face.materials[0]] + EPS),
        'both interface materials attain the maximum score');
    }
    check(dot(normalized(t.normal), expectedNormal[key]) > 1 - 1e-9,
      'normal points from the low material region to the high one');

    // Track every mesh index sitting on the triple junction line and the
    // pair faces that use it: the line must be stitched through shared
    // indices across tetrahedra and voxels.
    for (const i of t.face.indices) {
      const v = mesh.vertices[i];
      if (Math.abs(v[0] - 1.5) <= EPS && Math.abs(v[1] - 1.5) <= EPS) {
        if (!junctionOwners.has(i)) junctionOwners.set(i, new Set());
        junctionOwners.get(i).add(key);
      }
    }
  }

  check(pairSeen.size === 3, 'all three material pairs form interfaces');
  for (const pair of ['0,1', '0,2', '1,2']) check(pairSeen.has(pair), 'pair ' + pair + ' present');

  const junctionIndices = [...junctionOwners.keys()];
  check(junctionIndices.length >= 4, 'junction line crosses several voxels');
  check(junctionIndices.every((i) => junctionOwners.get(i).size === 3),
    'each junction line index is shared by all three pair interfaces');
  const zValues = new Set(junctionIndices.map((i) =>
    Math.round(mesh.vertices[i][2] / EPS)));
  check(zValues.size === junctionIndices.length, 'junction line points have distinct z levels');
});

// A single planar interface marched through many voxels: hand-computed
// area, orientation and index sharing across voxel/tetrahedron boundaries.
test('crossCell', () => {
  const dims = [4, 4, 4];
  const bounds = [[0, 0, 0], [4, 4, 4]];

  // s0 = x - 1.5, s1 = 1.5 - x: plane x = 1.5 spanning the 3 x 3 cell
  // column, so the exact area is 3 * 3 = 9.
  const planar = api.materialInterfaces(dims, (x) => [x - 1.5, 1.5 - x], bounds);
  const read1 = readMesh(planar, 2);
  let area = 0;
  for (const t of read1.triangles) {
    check(t.face.materials.join(',') === '0,1', 'only the 0,1 pair exists');
    for (const v of [t.p, t.q, t.r]) check(Math.abs(v[0] - 1.5) <= EPS, 'vertex on plane x=1.5');
    check(dot(normalized(t.normal), [-1, 0, 0]) > 1 - 1e-9, 'normal faces -x (material 0 to 1)');
    area += triangleArea(t);
  }
  check(Math.abs(area - 9) <= 1e-7, 'planar interface has hand-computed area 9');

  // A vertex on the shared voxel boundary y = 1 must be one index used by
  // faces coming from cells on both sides of that boundary.
  const boundaryFaces = new Map();
  for (const t of read1.triangles) {
    const centroidY = (t.p[1] + t.q[1] + t.r[1]) / 3;
    for (const i of t.face.indices) {
      if (Math.abs(planar.vertices[i][1] - 1) <= EPS) {
        if (!boundaryFaces.has(i)) boundaryFaces.set(i, new Set());
        boundaryFaces.get(i).add(centroidY < 1 ? 'low' : 'high');
      }
    }
  }
  check([...boundaryFaces.values()].some((sides) => sides.has('low') && sides.has('high')),
    'adjacent voxels share one mesh index on their common face');

  // Diagonal affine interface x + y = 2.5: every vertex must satisfy the
  // plane equation and every normal must match -grad(s0 - s1).
  const diagonal = api.materialInterfaces(
    dims, (x, y) => [x + y - 2.5, 2.5 - x - y], bounds);
  const read2 = readMesh(diagonal, 2);
  const expected = normalized([-1, -1, 0]);
  for (const t of read2.triangles) {
    for (const v of [t.p, t.q, t.r]) {
      check(Math.abs(v[0] + v[1] - 2.5) <= EPS, 'vertex lies on diagonal plane x+y=2.5');
    }
    check(dot(normalized(t.normal), expected) > 1 - 1e-9, 'diagonal normal orientation');
  }
});

// Ownership rules: constant top-score ties, a material that never owns a
// volume, and an interface passing exactly through original grid vertices.
test('tiePolicy', () => {
  const dims = [3, 3, 3];
  const bounds = [[0, 0, 0], [3, 3, 3]];

  // A constant field where two materials tie for the top score everywhere
  // (and a three-way tie) contains no interface at all.
  for (const scores of [() => [1, 1, 0], () => [1, 1, 1]]) {
    const mesh = api.materialInterfaces(dims, scores, bounds);
    check(mesh.faces.length === 0, 'constant tied scores produce no faces');
    check(mesh.vertices.length === 0, 'constant tied scores produce no vertices');
  }

  // s1 and s2 are identically zero: in the region x < 1.5 they tie for
  // the maximum, so the small-index rule assigns that whole region to
  // material 1. Material 2 never dominates a volume and must not appear on
  // any face; the interface against material 0 is labeled (0, 1).
  const tiedRegion = api.materialInterfaces(
    dims, (x) => [x - 1.5, 0, 0], bounds);
  const read1 = readMesh(tiedRegion, 3);
  check(read1.triangles.length > 0, 'tied region still forms an interface');
  for (const t of read1.triangles) {
    check(t.face.materials.join(',') === '0,1', 'tie region owned by the smallest tied index');
    for (const v of [t.p, t.q, t.r]) check(Math.abs(v[0] - 1.5) <= EPS, 'tie interface on x=1.5');
  }

  // A strictly dominated material (always far below the maximum) never
  // appears on a face.
  const dominated = api.materialInterfaces(
    dims, (x) => [x - 1.5, 1.5 - x, -10], bounds);
  const read2 = readMesh(dominated, 3);
  check(read2.triangles.length > 0, 'dominating materials still interface');
  for (const t of read2.triangles) {
    check(t.face.materials.join(',') === '0,1', 'never-dominant material gets no face');
    check(!t.face.materials.includes(2), 'face labels exclude the dominated material');
  }

  // Interface x = 2 passing exactly through original grid vertices. At
  // that plane s0 = s1 = s2 = 0, but material 2 only ties on the plane and
  // owns no volume on either side, so no (0,2)/(1,2) face may be created.
  const dims4 = [4, 4, 4];
  const bounds4 = [[0, 0, 0], [4, 4, 4]];
  const throughVertices = api.materialInterfaces(
    dims4, (x) => [x - 2, 2 - x, 0], bounds4);
  const read3 = readMesh(throughVertices, 3);
  check(read3.triangles.length > 0, 'vertex-aligned interface is emitted');
  let area = 0;
  for (const t of read3.triangles) {
    check(t.face.materials.join(',') === '0,1', 'planar-only tie material forms no new face');
    for (const v of [t.p, t.q, t.r]) {
      check(Math.abs(v[0] - 2) <= EPS, 'interface vertex coincides with a grid vertex');
      check(Number.isInteger(v[1]) && Number.isInteger(v[2]),
        'vertex-aligned plane meets grid edges at integer coordinates');
    }
    check(dot(normalized(t.normal), [-1, 0, 0]) > 1 - 1e-9, 'vertex-aligned normal orientation');
    area += triangleArea(t);
  }
  check(Math.abs(area - 9) <= 1e-7, 'vertex-aligned interface has area 9');
});
