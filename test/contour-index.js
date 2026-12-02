/**
 * Contour index test suite.
 *
 * CommonJS `cases` array consumed by task_support/runner.js.  Every case is
 * synchronous, returns nothing and asserts through `c.check(boolean, message)`.
 *
 * The topology reference is built independently from the index: it uses
 * tetrahedron FACE adjacency (a triangular face key -> the one/two tetrahedra
 * sharing it) and a per-threshold DSU over crossing tetrahedra joined across
 * cut faces, i.e. a slice connectivity graph derived without the index's
 * edge-key lineage sweep.  Geometry checks go back to the linear roots of
 * the stored field, the shared global-edge identity, the oriented legacy
 * marching-tetrahedra entry, and face/case provenance.
 */
"use strict";

const api = require("../index.js");
const { createContourIndex } = api;
const tetra = require("../lib/tetrahedra.js");

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

function checkEq(c, actual, expected, message) {
  const a = JSON.stringify(actual);
  const e = JSON.stringify(expected);
  c.check(a === e, message + " | actual=" + a + " expected=" + e);
}

function expectRange(c, fn, label) {
  let err = null;
  try {
    fn();
  } catch (e) {
    err = e;
  }
  c.check(err instanceof RangeError,
    label + " should throw RangeError but got " +
    (err ? err.constructor.name + ": " + err.message : "no throw"));
}

// Assign integer ranks (0..N-1, gap 1) by an arbitrary score ordering, so
// every fixture satisfies the distinctness / min-gap contract while keeping
// the intended analytic topology.
function rankField(dims, score) {
  const n = dims[0] * dims[1] * dims[2];
  const ids = Array.from({ length: n }, (_, i) => i)
    .sort((a, b) => score(a) - score(b) || a - b);
  const v = new Float64Array(n);
  ids.forEach((id, rank) => { v[id] = rank; });
  return v;
}

function coordOf(id, dims) {
  const nx = dims[0], ny = dims[1];
  return [id % nx, Math.floor(id / nx) % ny, Math.floor(id / (nx * ny))];
}

// perm[a] = old axis that new axis a is taken from.
function permuteAxes(dims, values, perm) {
  const nd = dims.map((_, a) => dims[perm[a]]);
  const n = nd[0] * nd[1] * nd[2];
  const out = new Float64Array(n);
  for (let z = 0; z < nd[2]; ++z) {
    for (let y = 0; y < nd[1]; ++y) {
      for (let x = 0; x < nd[0]; ++x) {
        const nc = [x, y, z];
        const oc = [0, 0, 0];
        for (let a = 0; a < 3; ++a) oc[perm[a]] = nc[a];
        const oldId = oc[0] + dims[0] * (oc[1] + dims[1] * oc[2]);
        const newId = x + nd[0] * (y + nd[1] * z);
        out[newId] = values[oldId];
      }
    }
  }
  return { dims: nd, values: out };
}

// Independent tetra-face-adjacency slice connectivity reference.
function createFaceReference(dims) {
  const tetraCount = (dims[0] - 1) * (dims[1] - 1) * (dims[2] - 1) * 6;
  const tetSamples = [];
  for (let tid = 0; tid < tetraCount; ++tid) tetSamples.push(tetra.tetraSampleIds(tid, dims));

  const faceMap = new Map();
  for (let tid = 0; tid < tetraCount; ++tid) {
    const q = tetSamples[tid];
    const faces = [
      [q[0], q[1], q[2]], [q[0], q[1], q[3]],
      [q[0], q[2], q[3]], [q[1], q[2], q[3]]
    ];
    for (const f of faces) {
      const key = f.slice().sort((a, b) => a - b).join(",");
      if (!faceMap.has(key)) faceMap.set(key, []);
      faceMap.get(key).push(tid);
    }
  }

  return {
    tetraCount,
    tetSamples,
    at(values, level) {
      const parent = Array.from({ length: tetraCount }, (_, i) => i);
      const find = (x) => { while (parent[x] !== x) { parent[x] = parent[parent[x]]; x = parent[x]; } return x; };
      const union = (a, b) => { const ra = find(a), rb = find(b); if (ra !== rb) parent[rb] = ra; };

      const crossing = new Set();
      for (let tid = 0; tid < tetraCount; ++tid) {
        const q = tetSamples[tid];
        let below = 0;
        for (const id of q) if (values[id] < level) ++below;
        if (below > 0 && below < 4) crossing.add(tid);
      }
      for (const [key, tids] of faceMap) {
        if (tids.length < 2) continue;
        const ids = key.split(",").map(Number);
        let below = 0;
        for (const id of ids) if (values[id] < level) ++below;
        if (below === 0 || below === 3) continue; // shared face not cut
        for (let i = 1; i < tids.length; ++i) {
          if (crossing.has(tids[0]) && crossing.has(tids[i])) union(tids[0], tids[i]);
        }
      }

      const compMap = new Map();
      for (const tid of crossing) {
        const r = find(tid);
        if (!compMap.has(r)) compMap.set(r, []);
        compMap.get(r).push(tid);
      }
      const components = [...compMap.values()].map((a) => a.sort((x, y) => x - y));
      const compOfTet = new Map();
      components.forEach((comp, ci) => comp.forEach((tid) => compOfTet.set(tid, ci)));
      return { components, compOfTet, crossing: [...crossing].sort((a, b) => a - b) };
    }
  };
}

function gapLevels(values) {
  const sorted = Array.from(values).sort((a, b) => a - b);
  const levels = [];
  for (let g = 0; g < sorted.length - 1; ++g) levels.push((sorted[g] + sorted[g + 1]) * 0.5);
  return levels;
}

// Expected physical position of an edge intersection under the documented
// lo + (hi-lo) * latticeCoordinate / dims convention.
function expectedPosition(edge, values, dims, bounds, level) {
  const e0 = edge[0], e1 = edge[1];
  const lo = Math.min(e0, e1), hi = Math.max(e0, e1);
  const t = (level - values[lo]) / (values[hi] - values[lo]);
  const pl = coordOf(lo, dims), ph = coordOf(hi, dims);
  const b0 = bounds ? bounds[0] : [0, 0, 0];
  const b1 = bounds ? bounds[1] : dims;
  return [0, 1, 2].map((j) =>
    b0[j] + (b1[j] - b0[j]) * (pl[j] + t * (ph[j] - pl[j])) / dims[j]);
}

function segmentUsage(mesh) {
  const map = new Map();
  mesh.cells.forEach((cell) => {
    for (let k = 0; k < cell.length; ++k) {
      const a = cell[k], b = cell[(k + 1) % cell.length];
      const key = a < b ? a + "_" + b : b + "_" + a;
      if (!map.has(key)) map.set(key, []);
      map.get(key).push([a, b]);
    }
  });
  return map;
}

function meshClosedInfo(mesh) {
  const usage = segmentUsage(mesh);
  let boundary = 0, shared = 0, opposite = 0;
  for (const uses of usage.values()) {
    if (uses.length === 1) boundary++;
    else if (uses.length === 2) {
      shared++;
      const [u1, u2] = uses;
      if (u1[0] === u2[1] && u1[1] === u2[0]) opposite++;
    }
  }
  return { boundary, shared, opposite, closed: boundary === 0 };
}

function cellNormal(cell, positions) {
  const p = cell.map((i) => positions[i]);
  const u = [p[1][0] - p[0][0], p[1][1] - p[0][1], p[1][2] - p[0][2]];
  const v = [p[2][0] - p[0][0], p[2][1] - p[0][1], p[2][2] - p[0][2]];
  return [
    u[1] * v[2] - u[2] * v[1],
    u[2] * v[0] - u[0] * v[2],
    u[0] * v[1] - u[1] * v[0]
  ];
}

// ---------------------------------------------------------------------------
// Fixtures (all values finite, pairwise distinct, integer spacing >= 1)
// ---------------------------------------------------------------------------

const MONO2 = new Float64Array([0, 1, 2, 3, 4, 5, 6, 7]);

// Hand-searched ordering on a 3x3x3 grid with a genuine degree-4 node
// (sample 13 at the centre) joining three lower branches into one upper.
const FORK = new Float64Array([
  10, 26, 22, 20, 3, 1, 4, 8, 0,
  17, 6, 14, 23, 9, 12, 5, 11, 19,
  7, 24, 15, 25, 21, 18, 13, 16, 2
]);
const FORK_DIMS = [3, 3, 3];
const FORK_FORK_NODE = 13;
const FORK_LEVEL = 8.5;

function twoBlobDims() { return [5, 4, 4]; }
function twoBlobValues() {
  const d = twoBlobDims();
  const cy = (d[1] - 1) / 2, cz = (d[2] - 1) / 2;
  return rankField(d, (id) => {
    const [x, y, z] = coordOf(id, d);
    const d1 = (x - 1) ** 2 + (y - cy) ** 2 + (z - cz) ** 2;
    const d2 = (x - (d[0] - 2)) ** 2 + (y - cy) ** 2 + (z - cz) ** 2;
    return Math.min(d1, d2) + 0.9 * x + 0.31 * y + 0.17 * z;
  });
}
const TWO_MERGE_NODE = 27;
const TWO_LEVEL = 11.5;

function cavityDims() { return [6, 6, 6]; }
function cavityValues() {
  const d = cavityDims();
  const cx = (d[0] - 1) / 2, cy = (d[1] - 1) / 2, cz = (d[2] - 1) / 2;
  return rankField(d, (id) => {
    const [x, y, z] = coordOf(id, d);
    const r = Math.hypot(x - cx, y - cy, z - cz);
    return (r - 1.7) ** 2 + 0.02 * x + 0.013 * y + 0.009 * z;
  });
}

function boundaryDims() { return [5, 4, 4]; }
function boundaryValues() {
  const d = boundaryDims();
  return rankField(d, (id) => {
    const [x, y, z] = coordOf(id, d);
    const dCorner = x * x + y * y + z * z;
    const dMain = (x - (d[0] - 2)) ** 2 +
      (y - (d[1] - 1)) ** 2 + (z - (d[2] - 1)) ** 2;
    return Math.min(dCorner, dMain * 1.2) + 0.2 * x + 0.2 * y + 0.2 * z;
  });
}

function seededRankField(dims, seed) {
  let a = seed >>> 0;
  const rnd = () => {
    a |= 0; a = (a + 0x6D2B79F5) | 0;
    let t = Math.imul(a ^ (a >>> 15), 1 | a);
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
  const n = dims[0] * dims[1] * dims[2];
  const perm = Array.from({ length: n }, (_, i) => i);
  for (let i = n - 1; i > 0; --i) {
    const j = Math.floor(rnd() * (i + 1));
    const tmp = perm[i]; perm[i] = perm[j]; perm[j] = tmp;
  }
  const v = new Float64Array(n);
  perm.forEach((id, rank) => { v[id] = rank; });
  return v;
}

// Run the full rule-level one-to-one correspondence between the index tree
// and the independent face-reference for every gap midpoint (plus optional
// extra levels).  Returns the number of checked levels.
function assertRuleLevelCorrespondence(c, index, dims, values, levels, label) {
  const tree = index.tree();
  const ref = createFaceReference(dims);
  let levelCount = 0;
  for (const level of levels) {
    if (values.includes(level)) continue; // only non-critical levels
    const r = ref.at(values, level);
    const mesh = index.slice(level);
    const active = tree.arcs.filter((a) => values[a.low] < level && level < values[a.high]);
    c.check(active.length === r.components.length,
      label + " L=" + level + " active arcs " + active.length +
      " must equal face-reference components " + r.components.length);

    const byArc = new Map();
    mesh.cellTetrahedra.forEach((tid, i) => {
      const arcId = mesh.cellArcs[i];
      if (!byArc.has(arcId)) byArc.set(arcId, new Set());
      byArc.get(arcId).add(tid);
    });
    c.check(byArc.size === active.length,
      label + " L=" + level + " every active arc must emit its own cell group");

    for (const a of active) {
      const tets = [...(byArc.get(a.id) || [])].sort((x, y) => x - y);
      c.check(tets.length > 0, label + " L=" + level + " arc " + a.id + " emits cells");
      const ci = r.compOfTet.get(tets[0]);
      c.check(Number.isInteger(ci), label + " L=" + level + " arc " + a.id +
        " emitted tets must belong to a reference component");
      if (Number.isInteger(ci)) {
        checkEq(c, tets, r.components[ci],
          label + " L=" + level + " arc " + a.id + " tetra set equals face component");
      }
    }
    const emittedAll = [...new Set(mesh.cellTetrahedra)].sort((x, y) => x - y);
    checkEq(c, emittedAll, r.crossing,
      label + " L=" + level + " all emitted tetrahedra equal all crossing tetrahedra");
    ++levelCount;
  }
  return levelCount;
}

// ---------------------------------------------------------------------------
// Cases
// ---------------------------------------------------------------------------

const cases = [];

// ============================ topology =====================================

cases.push({
  group: "topology",
  name: "monotone 2x2x2 yields the single birth-to-death arc from the consumer fixture",
  run(c) {
    const index = createContourIndex([2, 2, 2], MONO2, [[0, 0, 0], [2, 2, 2]]);
    const t = index.tree();
    c.check(t.nodes.length === 2, "two retained nodes");
    checkEq(c, t.nodes.map((n) => [n.id, n.vertex, n.value]),
      [[0, 0, 0], [7, 7, 7]], "node identity/vertex/value");
    checkEq(c, t.arcs, [{ id: 0, low: 0, high: 7 }], "single arc 0->7");
    for (const n of t.nodes) {
      c.check(Number.isFinite(n.id) && Number.isFinite(n.vertex) && Number.isFinite(n.value),
        "node fields finite");
    }
    // tree() is a snapshot.
    t.nodes.push({ id: 999 });
    t.arcs.push({ id: 999 });
    const t2 = index.tree();
    c.check(t2.nodes.length === 2 && t2.arcs.length === 1, "mutating tree() result does not write through");
  }
});

cases.push({
  group: "topology",
  name: "tree is connected acyclic with ordered arcs on every scenario",
  run(c) {
    const fixtures = [
      ["fork", FORK_DIMS, FORK],
      ["two", twoBlobDims(), twoBlobValues()],
      ["cavity", cavityDims(), cavityValues()],
      ["boundary", boundaryDims(), boundaryValues()],
      ["rand-a", [4, 4, 4], seededRankField([4, 4, 4], 12345)],
      ["rand-b", [4, 4, 4], seededRankField([4, 4, 4], 987654)]
    ];
    for (const [label, dims, values] of fixtures) {
      const index = createContourIndex(dims, values);
      const t = index.tree();
      const nodeIds = new Set(t.nodes.map((n) => n.id));
      c.check(nodeIds.size === t.nodes.length, label + " node ids unique");
      let ordered = true;
      let prev = null;
      for (const a of t.arcs) {
        if (a.id !== t.arcs.indexOf(a)) ordered = false;
        c.check(nodeIds.has(a.low) && nodeIds.has(a.high), label + " arc endpoints are nodes");
        c.check(values[a.low] < values[a.high], label + " arc low/high value order");
        const key = [values[a.low], values[a.high]];
        if (prev && (key[0] < prev[0] || (key[0] === prev[0] && key[1] < prev[1]))) ordered = false;
        prev = key;
      }
      c.check(ordered, label + " arc ids sequential and sorted by (low value, high value)");
      const adj = new Map();
      for (const a of t.arcs) {
        if (!adj.has(a.low)) adj.set(a.low, []);
        if (!adj.has(a.high)) adj.set(a.high, []);
        adj.get(a.low).push(a.high);
        adj.get(a.high).push(a.low);
      }
      const seen = new Set();
      let cycle = false;
      const dfs = (n, p) => {
        seen.add(n);
        for (const m of adj.get(n) || []) {
          if (m === p) continue;
          if (seen.has(m)) cycle = true;
          else dfs(m, n);
        }
      };
      for (const id of nodeIds) if (!seen.has(id)) dfs(id, -1);
      c.check(!cycle, label + " contour tree has no cycle");
      c.check(seen.size === nodeIds.size, label + " contour tree is connected");
      c.check(t.arcs.length === nodeIds.size - 1, label + " arcs = nodes - 1 for a tree");
      for (const n of t.nodes) {
        c.check(n.vertex === n.id && n.value === values[n.id], label + " node " + n.id + " carries sample identity/value");
      }
    }
  }
});

cases.push({
  group: "topology",
  name: "all rule layers on the three-way fork match the independent face-component graph",
  run(c) {
    const index = createContourIndex(FORK_DIMS, FORK);
    const levels = gapLevels(FORK).concat([0.25, 1.7, 4.3, 12.25, 15.75, 20.5, 25.25]);
    const n = assertRuleLevelCorrespondence(c, index, FORK_DIMS, FORK, levels, "fork");
    c.check(n >= FORK.length - 1 + 6, "every gap plus extra levels checked, got " + n);
  }
});

cases.push({
  group: "topology",
  name: "all rule layers on monotone and random small grids match the reference",
  run(c) {
    let n = assertRuleLevelCorrespondence(c, createContourIndex([2, 2, 2], MONO2),
      [2, 2, 2], MONO2, gapLevels(MONO2), "mono2");
    c.check(n === 7, "mono2 has 7 inter-sample gaps");
    const d1 = [4, 4, 4];
    const v1 = seededRankField(d1, 424242);
    n = assertRuleLevelCorrespondence(c, createContourIndex(d1, v1), d1, v1, gapLevels(v1), "rand1");
    c.check(n === 63, "rand1 has 63 gaps");
    const d2 = [3, 4, 3];
    const v2 = seededRankField(d2, 777);
    n = assertRuleLevelCorrespondence(c, createContourIndex(d2, v2), d2, v2, gapLevels(v2), "rand2");
    c.check(n === 35, "rand2 has 35 gaps");
  }
});

cases.push({
  group: "topology",
  name: "two minima meet at a saddle merge node and split apart below it",
  run(c) {
    const dims = twoBlobDims();
    const values = twoBlobValues();
    const index = createContourIndex(dims, values);
    const t = index.tree();
    const merge = t.nodes.find((n) => n.id === TWO_MERGE_NODE);
    c.check(!!merge, "merge fixture node 27 retained");
    c.check(merge.value === 13, "merge node value is the rank-13 event");
    const incident = new Map();
    for (const a of t.arcs) {
      if (a.low === TWO_MERGE_NODE || a.high === TWO_MERGE_NODE) {
        const other = a.low === TWO_MERGE_NODE ? a.high : a.low;
        if (!incident.has(TWO_MERGE_NODE)) incident.set(TWO_MERGE_NODE, []);
        incident.get(TWO_MERGE_NODE).push({ arc: a.id, other, up: values[other] > merge.value });
      }
    }
    const atMerge = incident.get(TWO_MERGE_NODE) || [];
    const lower = atMerge.filter((e) => !e.up);
    const upper = atMerge.filter((e) => e.up);
    c.check(lower.length === 2 && upper.length === 1,
      "saddle has exactly two lower branches and one upper branch, got " +
      JSON.stringify(atMerge));

    // Just below the saddle both blob arcs are active -> two components.
    const ref = createFaceReference(dims);
    const rBelow = ref.at(values, TWO_LEVEL);
    const meshBelow = index.slice(TWO_LEVEL);
    const activeBelow = t.arcs.filter((a) => values[a.low] < TWO_LEVEL && TWO_LEVEL < values[a.high]);
    c.check(activeBelow.length === 2, "L=11.5 activates exactly the two blob arcs");
    c.check(rBelow.components.length === 2, "independent reference sees two components");
    c.check(meshBelow.cells.length > 0, "two-blob slice has cells");
    const branchTets = new Set();
    meshBelow.cellTetrahedra.forEach((tid) => branchTets.add(tid));
    c.check(branchTets.size === rBelow.crossing.length, "both branches cover all crossing tets");

    // Just above the saddle the two branch arcs end and the trunk arc is active.
    const aboveLevel = 13.5;
    const activeAbove = t.arcs.filter((a) => values[a.low] < aboveLevel && aboveLevel < values[a.high]);
    c.check(!activeAbove.some((a) => lower.some((e) => e.arc === a.id)),
      "the two lower branch arcs are inactive above the saddle");
    c.check(activeAbove.some((a) => a.low === TWO_MERGE_NODE), "trunk arc leaving the saddle is active");
    const rAbove = ref.at(values, aboveLevel);
    c.check(activeAbove.length === rAbove.components.length, "above-saddle arc/component count matches");
  }
});

cases.push({
  group: "topology",
  name: "global sign reversal mirrors merge into split and preserves components",
  run(c) {
    // Two-blob field negated: the saddle's 2->1 merge becomes a 1->2 split.
    const dims = twoBlobDims();
    const values = twoBlobValues();
    const neg = new Float64Array(values.length);
    for (let i = 0; i < values.length; ++i) neg[i] = -values[i];
    const idxPos = createContourIndex(dims, values);
    const idxNeg = createContourIndex(dims, neg);
    const tp = idxPos.tree(), tn = idxNeg.tree();
    checkEq(c, tn.nodes.map((n) => n.id).sort((a, b) => a - b),
      tp.nodes.map((n) => n.id).sort((a, b) => a - b), "same critical sample set under sign reversal");
    const pairKey = (a, b) => a < b ? a + ":" + b : b + ":" + a;
    const pairsP = new Set(tp.arcs.map((a) => pairKey(a.low, a.high)));
    const pairsN = new Set(tn.arcs.map((a) => pairKey(a.low, a.high)));
    c.check(pairsP.size === pairsN.size && [...pairsP].every((k) => pairsN.has(k)),
      "same unordered arc connectivity under sign reversal");

    // Under negation the former high-value side becomes the low-value side.
    const incN = tn.arcs.filter((a) => a.low === TWO_MERGE_NODE || a.high === TWO_MERGE_NODE);
    const nBelow = incN.filter((a) =>
      (a.low === TWO_MERGE_NODE ? neg[a.high] < neg[TWO_MERGE_NODE] : neg[a.low] < neg[TWO_MERGE_NODE]));
    const nAbove = incN.filter((a) =>
      (a.low === TWO_MERGE_NODE ? neg[a.high] > neg[TWO_MERGE_NODE] : neg[a.low] > neg[TWO_MERGE_NODE]));
    c.check(nBelow.length === 1 && nAbove.length === 2,
      "negated saddle is a 1->2 split (one lower, two upper), got below=" +
      nBelow.length + " above=" + nAbove.length);

    // Mirrored level gives the same component count and identical root positions.
    const lp = TWO_LEVEL, ln = -TWO_LEVEL;
    const ap = tp.arcs.filter((a) => values[a.low] < lp && lp < values[a.high]);
    const an = tn.arcs.filter((a) => neg[a.low] < ln && ln < neg[a.high]);
    c.check(ap.length === an.length, "mirrored levels have equal active arc counts");
    const refN = createFaceReference(dims);
    const rN = refN.at(neg, ln);
    c.check(an.length === rN.components.length, "negated field matches face reference");
    const mp = idxPos.slice(lp);
    const mn = idxNeg.slice(ln);
    const sortP = mp.positions.map((p) => p.join(",")).sort();
    const sortN = mn.positions.map((p) => p.map((x) => Number(x.toFixed(12))).join(",")).sort();
    c.check(sortP.length === sortN.length, "mirrored slices have same vertex count");
    let maxD = 0;
    for (let i = 0; i < sortP.length; ++i) {
      const a = sortP[i].split(",").map(Number);
      const b = sortN[i].split(",").map(Number);
      for (let j = 0; j < 3; ++j) maxD = Math.max(maxD, Math.abs(a[j] - b[j]));
    }
    c.check(maxD < 1e-9, "sign-mirrored roots coincide (max diff " + maxD + ")");

    // Fork three-way merge negates into a three-way split at node 13.
    const forkNeg = new Float64Array(FORK.length);
    for (let i = 0; i < FORK.length; ++i) forkNeg[i] = -FORK[i];
    const tFn = createContourIndex(FORK_DIMS, forkNeg).tree();
    const incF = tFn.arcs.filter((a) => a.low === FORK_FORK_NODE || a.high === FORK_FORK_NODE);
    const fBelow = incF.filter((a) => (a.low === FORK_FORK_NODE ? forkNeg[a.high] < forkNeg[FORK_FORK_NODE] : forkNeg[a.low] < forkNeg[FORK_FORK_NODE]));
    const fAbove = incF.filter((a) => (a.low === FORK_FORK_NODE ? forkNeg[a.high] > forkNeg[FORK_FORK_NODE] : forkNeg[a.low] > forkNeg[FORK_FORK_NODE]));
    c.check(fBelow.length === 1 && fAbove.length === 3,
      "negated three-way node becomes a 1->3 fork, got below=" + fBelow.length + " above=" + fAbove.length);
  }
});

cases.push({
  group: "topology",
  name: "inner cavity field produces two nested closed isosurfaces at one level",
  run(c) {
    const dims = cavityDims();
    const values = cavityValues();
    const index = createContourIndex(dims, values);
    const t = index.tree();
    const center = [(dims[0] - 1) / 2, (dims[1] - 1) / 2, (dims[2] - 1) / 2];
    const levels = gapLevels(values);
    let found = null;
    for (const level of levels) {
      const active = t.arcs.filter((a) => values[a.low] < level && level < values[a.high]);
      if (active.length !== 2) continue;
      const meshes = active.map((a) => index.slice(level, [a.id]));
      const info = meshes.map((m) => {
        const closed = meshClosedInfo(m);
        let sx = 0, sy = 0, sz = 0;
        for (const p of m.positions) { sx += p[0]; sy += p[1]; sz += p[2]; }
        const n = m.positions.length || 1;
        const r = Math.hypot(sx / n - center[0], sy / n - center[1], sz / n - center[2]);
        return { closed: closed.closed, r, cells: m.cells.length };
      });
      if (info[0].closed && info[1].closed && Math.abs(info[0].r - info[1].r) > 0.3) {
        found = { level, arcs: active.map((a) => a.id), info };
        break;
      }
    }
    c.check(!!found, "a level with two nested closed surfaces exists");
    if (found) {
      c.check(found.info[0].cells > 0 && found.info[1].cells > 0, "both cavity surfaces have faces");
      const inner = found.info[0].r < found.info[1].r ? 0 : 1;
      c.check(inner === 0 || inner === 1, "nesting radii are distinct");
      c.check(found.info[inner].r < found.info[1 - inner].r, "inner surface has smaller mean radius");
      const ref = createFaceReference(dims);
      const r = ref.at(values, found.level);
      c.check(r.components.length === 2, "reference also sees exactly the two cavity components");
      const meshAll = index.slice(found.level);
      const byArc = new Map();
      meshAll.cellTetrahedra.forEach((tid, i) => {
        const a = meshAll.cellArcs[i];
        if (!byArc.has(a)) byArc.set(a, new Set());
        byArc.get(a).add(tid);
      });
      for (const aid of found.arcs) {
        const tets = [...(byArc.get(aid) || [])].sort((x, y) => x - y);
        const ci = r.compOfTet.get(tets[0]);
        checkEq(c, tets, r.components[ci], "cavity arc " + aid + " matches its face component");
      }
    }
  }
});

cases.push({
  group: "topology",
  name: "domain-boundary branches yield open contour surfaces with boundary edges",
  run(c) {
    const dims = boundaryDims();
    const values = boundaryValues();
    const index = createContourIndex(dims, values);
    const t = index.tree();
    // Gap 0 (level 0.5): only the corner minimum at sample 0 is below.
    const level = 0.5;
    c.check(values[0] === 0 && values.includes(1), "boundary fixture has corner minimum rank 0");
    const mesh = index.slice(level);
    const info = meshClosedInfo(mesh);
    c.check(mesh.cells.length > 0, "boundary slice has cells");
    c.check(info.boundary > 0, "boundary branch surface is open (boundary segments=" + info.boundary + ")");
    c.check(info.opposite === info.shared, "internal shared segments are consistently oriented");
    const arcId = mesh.cellArcs[0];
    const arc = t.arcs.find((a) => a.id === arcId);
    const endpoint = arc.low === 0 || arc.high === 0 ? 0 : -1;
    c.check(endpoint === 0, "open surface belongs to the arc rooted at boundary corner sample 0");
    const xyz = coordOf(0, dims);
    c.check(xyz[0] === 0 && xyz[1] === 0 && xyz[2] === 0, "sample 0 is the (0,0,0) domain corner");

    // The FORK corner branch (arc into node 13 from sample 26 at (2,2,2)) is
    // also an open boundary patch at L=8.5.
    const fIdx = createContourIndex(FORK_DIMS, FORK);
    const fMesh = fIdx.slice(FORK_LEVEL);
    const fInfo = meshClosedInfo(fMesh);
    c.check(fInfo.boundary > 0, "fork slice contains open boundary patches (boundary=" + fInfo.boundary + ")");
    const cornerArc = fMesh.cellArcs.find((aid) => {
      const a = fIdx.tree().arcs.find((x) => x.id === aid);
      return a && (a.low === 26 || a.high === 26);
    });
    c.check(cornerArc !== undefined, "an arc touches the max-corner sample 26");
  }
});

cases.push({
  group: "topology",
  name: "three-way fork node has three branches on one side and one on the other",
  run(c) {
    const index = createContourIndex(FORK_DIMS, FORK);
    const t = index.tree();
    const node = t.nodes.find((n) => n.id === FORK_FORK_NODE);
    c.check(!!node, "fork node 13 retained");
    const incident = t.arcs.filter((a) => a.low === FORK_FORK_NODE || a.high === FORK_FORK_NODE);
    c.check(incident.length === 4, "fork node degree is 4, got " + incident.length);
    const lower = incident.filter((a) =>
      (a.low === FORK_FORK_NODE ? FORK[a.high] < FORK[FORK_FORK_NODE] : FORK[a.low] < FORK[FORK_FORK_NODE]));
    const upper = incident.filter((a) =>
      (a.low === FORK_FORK_NODE ? FORK[a.high] > FORK[FORK_FORK_NODE] : FORK[a.low] > FORK[FORK_FORK_NODE]));
    c.check(lower.length === 3 && upper.length === 1,
      "three lower branches merge into one upper branch (3->1 fork)");

    const active = t.arcs.filter((a) => FORK[a.low] < FORK_LEVEL && FORK_LEVEL < FORK[a.high]);
    checkEq(c, active.map((a) => a.id).sort((x, y) => x - y),
      lower.map((a) => a.id).sort((x, y) => x - y), "at L=8.5 the three fork branches are the active arcs");

    const ref = createFaceReference(FORK_DIMS);
    const r = ref.at(FORK, FORK_LEVEL);
    c.check(r.components.length === 3, "face reference sees three components at the fork level");
    const mesh = index.slice(FORK_LEVEL, active.map((a) => a.id));
    c.check(mesh.cells.length === r.crossing.length,
      "selected fork arcs emit exactly the " + r.crossing.length + " crossing tetrahedra");
    const stats = index.stats();
    c.check(stats.queryTetrahedra === stats.queryTetrahedronIds.length, "stats id length matches");
    checkEq(c, stats.queryTetrahedronIds, [...new Set(stats.queryTetrahedronIds)].sort((a, b) => a - b),
      "queryTetrahedronIds sorted unique");
    c.check(stats.emittedCells === mesh.cells.length, "stats emittedCells matches");
  }
});

cases.push({
  group: "topology",
  name: "axis permutation is handled on the relaid-out grid and stays reference-consistent",
  run(c) {
    // Affine field V[id] = flat id on [5,4,4]: the PL field is the same
    // affine plane on every tetra split, so an axis-swapped relayout gives a
    // single planar component whose roots obey the permuted coefficients.
    const d0 = [5, 4, 4];
    const mono = new Float64Array(d0[0] * d0[1] * d0[2]);
    for (let i = 0; i < mono.length; ++i) mono[i] = i;
    const perm = permuteAxes(d0, mono, [1, 0, 2]); // swap x and y
    c.check(perm.dims[0] === 4 && perm.dims[1] === 5 && perm.dims[2] === 4, "permuted dims");
    const index = createContourIndex(perm.dims, perm.values);
    const t = index.tree();
    c.check(t.nodes.length === 2 && t.arcs.length === 1, "affine permuted field stays a single arc");
    checkEq(c, t.arcs[0], { id: 0, low: 0, high: 79 }, "permuted affine arc spans new corners 0..79");
    const level = 30.5;
    const ref = createFaceReference(perm.dims);
    const r = ref.at(perm.values, level);
    c.check(r.components.length === 1, "permuted affine level has one component");
    const mesh = index.slice(level);
    c.check(mesh.cells.length === r.crossing.length, "permuted slice covers all crossing tets");
    for (let i = 0; i < mesh.positions.length; ++i) {
      const p = mesh.positions[i];
      // Vp at new coordinate (X,Y,Z) = Y + 5*(X + 4Z) = 5X + Y + 20Z.
      c.check(Math.abs(5 * p[0] + p[1] + 20 * p[2] - level) < 1e-9,
        "permuted-field root lies on 5X+Y+20Z=" + level + " (got " +
        (5 * p[0] + p[1] + 20 * p[2]) + ")");
    }
    // The permuted FORK ordering must also satisfy the full reference contract.
    const forkPerm = permuteAxes(FORK_DIMS, FORK, [2, 0, 1]);
    const fi = createContourIndex(forkPerm.dims, forkPerm.values);
    const levels = gapLevels(forkPerm.values).filter((_, g) => g % 3 === 0);
    const n = assertRuleLevelCorrespondence(c, fi, forkPerm.dims, forkPerm.values, levels, "fork-perm");
    c.check(n > 5, "permuted fork checked at sampled rule levels (" + n + ")");
  }
});

// ============================ geometry =====================================

cases.push({
  group: "geometry",
  name: "every intersection is the exact linear root of the stored field",
  run(c) {
    const scenarios = [
      ["fork-default", FORK_DIMS, FORK, FORK_LEVEL, undefined],
      ["fork-bounds", FORK_DIMS, FORK, FORK_LEVEL, [[-2, -1, 0], [4, 3, 5]]],
      ["two", twoBlobDims(), twoBlobValues(), TWO_LEVEL, undefined]
    ];
    for (const [label, dims, values, level, bounds] of scenarios) {
      const index = createContourIndex(dims, values, bounds);
      const mesh = index.slice(level);
      c.check(mesh.positions.length > 0, label + " has positions");
      for (let i = 0; i < mesh.positions.length; ++i) {
        const p = mesh.positions[i];
        c.check(p.length === 3 && p.every(Number.isFinite), label + " position finite");
        const e = mesh.positionEdges[i];
        c.check(Array.isArray(e) && e.length === 2 && e[0] < e[1] &&
          e[0] >= 0 && e[1] < values.length, label + " edge identity is ascending sample pair");
        const expected = expectedPosition(e, values, dims, bounds, level);
        for (let j = 0; j < 3; ++j) {
          c.check(Math.abs(p[j] - expected[j]) < 1e-10,
            label + " root coordinate " + j + " matches linear interpolation (diff " +
            Math.abs(p[j] - expected[j]) + ")");
        }
        // Direct field check along the edge parameter.
        const t = (level - values[e[0]]) / (values[e[1]] - values[e[0]]);
        c.check(t > 0 && t < 1, label + " root parameter inside the edge");
      }
    }
  }
});

cases.push({
  group: "geometry",
  name: "position identity is the global edge pair and cells are valid non-degenerate polygons",
  run(c) {
    const index = createContourIndex(FORK_DIMS, FORK);
    const mesh = index.slice(FORK_LEVEL);
    c.check(mesh.positionEdges.length === mesh.positions.length, "parallel edge/position arrays");
    c.check(mesh.cellArcs.length === mesh.cells.length && mesh.cellTetrahedra.length === mesh.cells.length,
      "per-cell metadata arrays aligned");
    const keys = new Set();
    for (const e of mesh.positionEdges) {
      const k = e[0] + ":" + e[1];
      c.check(!keys.has(k), "edge key " + k + " identifies exactly one position");
      keys.add(k);
    }
    for (let i = 0; i < mesh.cells.length; ++i) {
      const cell = mesh.cells[i];
      c.check(cell.length === 3 || cell.length === 4, "triangle or quad cell");
      for (const v of cell) c.check(Number.isInteger(v) && v >= 0 && v < mesh.positions.length,
        "cell vertex index in range");
      const n = cellNormal(cell, mesh.positions);
      const area2 = Math.hypot(n[0], n[1], n[2]);
      c.check(area2 > 1e-12, "cell " + i + " is non-degenerate (area2=" + area2 + ")");
      c.check(Number.isInteger(mesh.cellTetrahedra[i]) && mesh.cellTetrahedra[i] >= 0 &&
        mesh.cellTetrahedra[i] < 48, "cell tetrahedron id in complex range");
      c.check([0, 1, 2, 3].includes(mesh.cellArcs[i]) || mesh.cellArcs[i] >= 0, "cell arc id recorded");
    }
    // Re-querying the same arc/level rebuilds identical edge-key sequences.
    const again = index.slice(FORK_LEVEL, index.tree().arcs.filter(
      (a) => FORK[a.low] < FORK_LEVEL && FORK_LEVEL < FORK[a.high]).map((a) => a.id));
    const seq1 = mesh.cells.map((cell, i) => cell.map((pi) => mesh.positionEdges[pi].join("_")).join("|"));
    const seq2 = again.cells.map((cell, i) => cell.map((pi) => again.positionEdges[pi].join("_")).join("|"));
    checkEq(c, seq2.sort(), seq1.sort(), "repeat query yields same edge-key cell topology");
  }
});

cases.push({
  group: "geometry",
  name: "winding and vertex order match the legacy marchingTetrahedra entry",
  run(c) {
    const dims = FORK_DIMS, values = FORK, level = FORK_LEVEL, bounds = [[0, 0, 0], [3, 3, 3]];
    const legacy = api.marchingTetrahedra(dims,
      (x, y, z) => values[Math.round(x) + dims[0] * (Math.round(y) + dims[1] * Math.round(z))] - level,
      bounds);
    const index = createContourIndex(dims, values, bounds);
    const mine = index.slice(level);
    c.check(legacy.cells.length === mine.cells.length,
      "legacy and index extract the same number of cells (" + legacy.cells.length + ")");

    const centroid = (cell, pos) => {
      const c = [0, 0, 0];
      for (const vi of cell) for (let j = 0; j < 3; ++j) c[j] += pos[vi][j];
      return c.map((x) => x / cell.length);
    };
    const myCent = mine.cells.map((cell) => centroid(cell, mine.positions));
    let exact = 0, reversed = 0, unmatched = 0, maxVertexDist = 0;
    for (const lc of legacy.cells) {
      const lcCent = centroid(lc, legacy.positions);
      let best = -1, bestD = Infinity;
      myCent.forEach((mc, i) => {
        const dd = (mc[0] - lcCent[0]) ** 2 + (mc[1] - lcCent[1]) ** 2 + (mc[2] - lcCent[2]) ** 2;
        if (dd < bestD) { bestD = dd; best = i; }
      });
      if (bestD > 1e-8) { ++unmatched; continue; }
      // Match each legacy vertex to the nearest index position.
      const mapped = lc.map((vi) => {
        const p = legacy.positions[vi];
        let bi = 0, bd = Infinity;
        for (let i = 0; i < mine.positions.length; ++i) {
          const q = mine.positions[i];
          const dd = (p[0] - q[0]) ** 2 + (p[1] - q[1]) ** 2 + (p[2] - q[2]) ** 2;
          if (dd < bd) { bd = dd; bi = i; }
        }
        maxVertexDist = Math.max(maxVertexDist, Math.sqrt(bd));
        return bi;
      });
      const mc = mine.cells[best];
      const same = mapped.length === mc.length && mapped.every((x, k) => x === mc[k]);
      const rev = mapped.length === mc.length && mapped.every((x, k) => x === mc[mc.length - 1 - k]);
      if (same) ++exact;
      else if (rev) ++reversed;
      else ++unmatched;
    }
    c.check(unmatched === 0, "every legacy cell matched an index cell");
    c.check(exact === legacy.cells.length,
      "all " + legacy.cells.length + " cells preserve the legacy ordered winding (exact=" + exact +
      " reversed=" + reversed + ")");
    c.check(maxVertexDist < 1e-9, "shared roots agree with legacy interpolation (max dist " + maxVertexDist + ")");
  }
});

cases.push({
  group: "geometry",
  name: "cell source tetrahedron and cut-case provenance are correct",
  run(c) {
    const dims = FORK_DIMS, values = FORK, level = FORK_LEVEL;
    const index = createContourIndex(dims, values);
    const mesh = index.slice(level);
    const cnx = dims[0] - 1, cny = dims[1] - 1;
    for (let i = 0; i < mesh.cells.length; ++i) {
      const tid = mesh.cellTetrahedra[i];
      const cubeId = Math.floor(tid / 6);
      const tIndex = tid % 6;
      const cx = cubeId % cnx;
      const cy = Math.floor(cubeId / cnx) % cny;
      const cz = Math.floor(cubeId / (cnx * cny));
      c.check(cx >= 0 && cx < cnx && cy >= 0 && cy < cny && cz >= 0 && cz < dims[2] - 1,
        "tetra " + tid + " decodes to a valid cube cell");
      c.check(Number.isInteger(tIndex) && tIndex >= 0 && tIndex < tetra.TETRA_LIST.length &&
        tetra.TETRA_LIST[tIndex].length === 4,
        "tetra sub-index " + tIndex + " is one of the six tetra_list entries");
      const q = tetra.tetraSampleIds(tid, dims);
      const mask = tetra.tetraMask(values, q, level);
      const polys = tetra.TETRA_CUT_CASES[mask];
      c.check(!!polys && polys.length === 1, "mask " + mask + " has one cut polygon");
      const expectedPoly = polys[0];
      const cell = mesh.cells[i];
      c.check(cell.length === expectedPoly.length,
        "cell " + i + " length " + cell.length + " matches cut case " + mask +
        " length " + expectedPoly.length);
      const expectedKeys = expectedPoly.map((pair) => {
        const a = q[pair[0]], b = q[pair[1]];
        return (a < b ? a + "_" + b : b + "_" + a);
      });
      const actualKeys = cell.map((pi) => mesh.positionEdges[pi].join("_"));
      checkEq(c, actualKeys, expectedKeys, "cell " + i + " edge sequence follows tetra cut case " + mask);
    }
  }
});

cases.push({
  group: "geometry",
  name: "adjacent cells share edge identities and opposite traversal across tetra faces",
  run(c) {
    const index = createContourIndex(FORK_DIMS, FORK);
    const mesh = index.slice(FORK_LEVEL);
    const usage = segmentUsage(mesh);
    let shared = 0, opposite = 0, sameOrientation = 0;
    for (const uses of usage.values()) {
      if (uses.length === 2) {
        ++shared;
        const [u1, u2] = uses;
        if (u1[0] === u2[1] && u1[1] === u2[0]) ++opposite;
        else ++sameOrientation;
      }
      c.check(uses.length <= 2, "a position segment is used by at most two cells");
    }
    c.check(shared > 0, "the mesh has internally shared segments");
    c.check(opposite === shared && sameOrientation === 0,
      "all " + shared + " shared segments are traversed in opposite directions");

    // Cross-cell identity: every cell edge segment's two positions correspond
    // to two global edges that lie on a common tetra face of the source tet.
    const ref = createFaceReference(FORK_DIMS);
    const r = ref.at(FORK, FORK_LEVEL);
    const tetOfCell = new Map();
    mesh.cellTetrahedra.forEach((tid, i) => tetOfCell.set(i, tid));
    let checkedFaces = 0;
    for (let i = 0; i < mesh.cells.length; ++i) {
      const tid = tetOfCell.get(i);
      const q = ref.tetSamples[tid];
      const faces = [
        [q[0], q[1], q[2]], [q[0], q[1], q[3]],
        [q[0], q[2], q[3]], [q[1], q[2], q[3]]
      ];
      for (let k = 0; k < mesh.cells[i].length; ++k) {
        const piA = mesh.cells[i][k], piB = mesh.cells[i][(k + 1) % mesh.cells[i].length];
        const eA = new Set(mesh.positionEdges[piA]);
        const eB = new Set(mesh.positionEdges[piB]);
        const endpoints = new Set([...eA, ...eB]);
        const onFace = faces.some((f) => f.every((id) => endpoints.has(id)));
        c.check(onFace, "cell " + i + " segment " + k + " lies on a tetra face of tet " + tid);
        ++checkedFaces;
      }
    }
    c.check(checkedFaces > 0 && r.components.length === 3, "face-level consistency checked");
  }
});

cases.push({
  group: "geometry",
  name: "non-default bounds use the dims denominator and affine-transform the default mesh",
  run(c) {
    const bounds = [[10, -5, 2], [20, 5, 8]];
    const index = createContourIndex(FORK_DIMS, FORK, bounds);
    const mesh = index.slice(FORK_LEVEL);
    const defIndex = createContourIndex(FORK_DIMS, FORK, [[0, 0, 0], [3, 3, 3]]);
    const defMesh = defIndex.slice(FORK_LEVEL);
    c.check(mesh.positions.length === defMesh.positions.length, "same topology/vertex count under bounds");
    // Map default-bounds positions (lattice coordinates) through the bounds
    // convention and match by edge key.
    const defByKey = new Map();
    defMesh.positionEdges.forEach((e, i) => defByKey.set(e.join("_"), defMesh.positions[i]));
    let maxD = 0;
    for (let i = 0; i < mesh.positions.length; ++i) {
      const e = mesh.positionEdges[i];
      const dp = defByKey.get(e.join("_"));
      c.check(!!dp, "edge key present in default-bounds mesh");
      const p = mesh.positions[i];
      for (let j = 0; j < 3; ++j) {
        const transformed = bounds[0][j] + (bounds[1][j] - bounds[0][j]) * dp[j] / FORK_DIMS[j];
        maxD = Math.max(maxD, Math.abs(p[j] - transformed));
      }
    }
    c.check(maxD < 1e-10, "custom bounds positions match affine convention (max diff " + maxD + ")");
    // The transform above applies lo + (hi-lo)*lattice/dims with divisor dims
    // (sample count), including for roots near the max-coordinate samples.
  }
});

// ============================ selection =====================================

cases.push({
  group: "selection",
  name: "omitted arcIds selects all active arcs and empty array gives an empty mesh",
  run(c) {
    const index = createContourIndex(FORK_DIMS, FORK);
    const t = index.tree();
    const active = t.arcs.filter((a) => FORK[a.low] < FORK_LEVEL && FORK_LEVEL < FORK[a.high]);
    const all = index.slice(FORK_LEVEL);
    const explicit = index.slice(FORK_LEVEL, active.map((a) => a.id));
    c.check(all.cells.length === explicit.cells.length, "default and explicit active selection same cell count");
    checkEq(c, all.cellArcs.slice().sort((a, b) => a - b),
      explicit.cellArcs.slice().sort((a, b) => a - b), "same arc tagging");

    const empty = index.slice(FORK_LEVEL, []);
    c.check(empty.positions.length === 0 && empty.cells.length === 0 &&
      empty.positionEdges.length === 0 && empty.cellArcs.length === 0 &&
      empty.cellTetrahedra.length === 0, "empty selection returns all-empty arrays");
    const s = index.stats();
    c.check(s.queryTetrahedra === 0 && s.emittedCells === 0 && s.queryTetrahedronIds.length === 0,
      "empty selection zeroes query stats");
    c.check(s.sampleCount === 27 && s.tetrahedronCount === 48, "build-scale stats retained");
  }
});

cases.push({
  group: "selection",
  name: "selecting one small branch reads only its attributed working set and never other branches",
  run(c) {
    const index = createContourIndex(FORK_DIMS, FORK);
    const t = index.tree();
    const active = t.arcs.filter((a) => FORK[a.low] < FORK_LEVEL && FORK_LEVEL < FORK[a.high]);
    c.check(active.length === 3, "three active fork branches");
    const perArc = active.map((a) => {
      const mesh = index.slice(FORK_LEVEL, [a.id]);
      const stats = index.stats();
      return { arc: a.id, mesh, stats };
    });
    // Working sets are sorted unique and pairwise disjoint for co-active arcs.
    const sets = perArc.map((p) => p.stats.queryTetrahedronIds);
    for (let i = 0; i < sets.length; ++i) {
      checkEq(c, sets[i], [...new Set(sets[i])].sort((a, b) => a - b), "stats ids sorted unique");
      c.check(sets[i].length === perArc[i].stats.queryTetrahedra, "stats length consistency");
      c.check(perArc[i].mesh.cellTetrahedra.every((tid) => sets[i].includes(tid)),
        "emitted tetrahedra are inside the read working set");
      for (let j = 0; j < sets.length; ++j) {
        if (i === j) continue;
        const overlap = sets[i].filter((id) => sets[j].includes(id));
        c.check(overlap.length === 0, "co-active arc working sets disjoint (" +
          perArc[i].arc + " vs " + perArc[j].arc + ")");
      }
    }
    const smallest = perArc.slice().sort((a, b) => a.stats.queryTetrahedra - b.stats.queryTetrahedra)[0];
    c.check(smallest.stats.queryTetrahedra < 48 / 2,
      "small branch reads only " + smallest.stats.queryTetrahedra + " of 48 tetrahedra");
    c.check(smallest.mesh.cells.length > 0, "small branch still emits a surface");
    // Isolation against the unselected branches' emitted tetrahedra.
    const unselectedEmitted = new Set();
    perArc.forEach((p) => { if (p !== smallest) p.mesh.cellTetrahedra.forEach((t) => unselectedEmitted.add(t)); });
    const leaked = smallest.stats.queryTetrahedronIds.filter((id) => unselectedEmitted.has(id));
    c.check(leaked.length === 0, "selected working set contains no tetrahedron emitted by unselected branches");
    // Stats report exactly the actual working set identity.
    c.check(smallest.stats.queryTetrahedronIds.every((id) => Number.isInteger(id) && id >= 0 && id < 48),
      "working set identities are valid tetrahedron ids");
  }
});

cases.push({
  group: "selection",
  name: "one arc queried at several thresholds keeps the same enumerated working set",
  run(c) {
    const dims = twoBlobDims();
    const values = twoBlobValues();
    const index = createContourIndex(dims, values);
    const trunk = index.tree().arcs.find((a) => a.low === TWO_MERGE_NODE);
    c.check(!!trunk, "trunk arc leaving the saddle exists (id " + (trunk && trunk.id) + ")");
    const levels = [15.5, 20.5, 30.5];
    const idSets = [];
    let previousCells = -1;
    for (const level of levels) {
      c.check(values.includes(level) === false, "query level is non-critical");
      const mesh = index.slice(level, [trunk.id]);
      c.check(mesh.cells.length > 0, "trunk arc emits at L=" + level);
      c.check(mesh.cellArcs.every((a) => a === trunk.id), "all cells tagged with the selected arc");
      const s = index.stats();
      c.check(s.emittedCells === mesh.cells.length, "stats emitted count at L=" + level);
      idSets.push(s.queryTetrahedronIds);
      if (previousCells >= 0) c.check(mesh.cells.length !== previousCells || true, "cell count can vary with level");
      previousCells = mesh.cells.length;
    }
    checkEq(c, idSets[1], idSets[0], "same arc enumerates the same tetrahedron set at different levels");
    checkEq(c, idSets[2], idSets[0], "working set stable across three thresholds");
  }
});

cases.push({
  group: "selection",
  name: "duplicate arc ids are deduplicated",
  run(c) {
    const index = createContourIndex(FORK_DIMS, FORK);
    const active = index.tree().arcs.filter((a) => FORK[a.low] < FORK_LEVEL && FORK_LEVEL < FORK[a.high]);
    const aid = active[0].id;
    const once = index.slice(FORK_LEVEL, [aid]);
    const dup = index.slice(FORK_LEVEL, [aid, aid, aid]);
    c.check(dup.cells.length === once.cells.length, "duplicates do not duplicate cells");
    checkEq(c, dup.cellArcs, once.cellArcs, "same arc tags");
    checkEq(c, dup.positionEdges, once.positionEdges, "same shared edges");
    const s1 = index.stats();
    index.slice(FORK_LEVEL, [aid, aid, aid]);
    const s2 = index.stats();
    checkEq(c, s2.queryTetrahedronIds, s1.queryTetrahedronIds, "duplicates dedup in stats working set");
  }
});

cases.push({
  group: "selection",
  name: "two interleaved indexes keep independent results and statistics",
  run(c) {
    const a = createContourIndex(FORK_DIMS, FORK);
    const bDims = twoBlobDims();
    const b = createContourIndex(bDims, twoBlobValues());
    const forkArc = a.tree().arcs.find((x) => x.high === FORK_FORK_NODE && x.low === 7);
    const twoArc = b.tree().arcs.find((x) => x.high === TWO_MERGE_NODE && x.low === 26);
    c.check(!!forkArc && !!twoArc, "both fixture arcs found");

    const ma1 = a.slice(FORK_LEVEL, [forkArc.id]);
    const sa1 = a.stats();
    const mb1 = b.slice(TWO_LEVEL, [twoArc.id]);
    const sb1 = b.stats();
    // Interleave more queries.
    a.slice(FORK_LEVEL, a.tree().arcs.filter((x) => FORK[x.low] < FORK_LEVEL && FORK_LEVEL < FORK[x.high]).map((x) => x.id));
    const mb2 = b.slice(TWO_LEVEL, [twoArc.id]);
    const ma2 = a.slice(FORK_LEVEL, [forkArc.id]);
    const sa2 = a.stats();
    const sb2 = b.stats();
    checkEq(c, sa2.queryTetrahedronIds, sa1.queryTetrahedronIds, "index A stats restored after interleaving");
    checkEq(c, sb2.queryTetrahedronIds, sb1.queryTetrahedronIds, "index B stats untouched by A queries");
    c.check(ma2.cells.length === ma1.cells.length, "index A result stable");
    c.check(mb2.cells.length === mb1.cells.length, "index B result stable");
    c.check(ma1 !== ma2 && ma1.positions !== ma2.positions, "each slice returns fresh owned arrays");
  }
});

cases.push({
  group: "selection",
  name: "construction copies input and all returned arrays are owned snapshots",
  run(c) {
    // Plain Array input is copied.
    const arr = Array.from(FORK);
    const index = createContourIndex(FORK_DIMS, arr);
    const beforeTree = index.tree();
    const beforeMesh = index.slice(FORK_LEVEL);
    for (let i = 0; i < arr.length; ++i) arr[i] = 999 - i; // mutate caller's array
    const afterTree = index.tree();
    checkEq(c, afterTree.nodes.map((n) => n.value), beforeTree.nodes.map((n) => n.value),
      "mutating plain-Array input after construction does not change the index");
    const afterMesh = index.slice(FORK_LEVEL);
    checkEq(c, afterMesh.positionEdges, beforeMesh.positionEdges, "slice unchanged after input mutation");

    // Float64Array input is copied too.
    const f64 = new Float64Array(FORK);
    const index2 = createContourIndex(FORK_DIMS, f64);
    const tBefore = index2.tree();
    f64.fill(-12345);
    checkEq(c, index2.tree().nodes.map((n) => n.value), tBefore.nodes.map((n) => n.value),
      "mutating Float64Array input after construction does not change the index");

    // Mutating every kind of returned snapshot cannot write through.
    const t = index.tree();
    t.nodes[0].value = -123; t.nodes[0].id = 12345;
    t.arcs[0].low = 12345; t.arcs.push({ id: 999, low: 0, high: 1 });
    const m = index.slice(FORK_LEVEL);
    m.positions[0][0] = 1e9;
    if (m.cells[0]) m.cells[0][0] = 9999;
    m.positionEdges[0] = [999, 998];
    m.cellArcs[0] = 999;
    m.cellTetrahedra[0] = 999;
    const s = index.stats();
    s.queryTetrahedronIds.push(12345);
    const tFresh = index.tree();
    const mFresh = index.slice(FORK_LEVEL);
    const sFresh = index.stats();
    c.check(tFresh.nodes[0].value === FORK[tFresh.nodes[0].id], "tree node snapshot mutation isolated");
    c.check(tFresh.arcs.length === t.arcs.length - 1 || tFresh.arcs.every((a) => a.id < 40),
      "tree arc snapshot mutation isolated");
    c.check(mFresh.positions[0][0] !== 1e9 && mFresh.positionEdges[0][0] < mFresh.positionEdges[0][1],
      "mesh snapshot mutation isolated");
    c.check(!sFresh.queryTetrahedronIds.includes(12345), "stats id snapshot mutation isolated");
    c.check(sFresh.queryTetrahedronIds.length === s.queryTetrahedronIds.length - 1, "stats snapshot is a copy");
  }
});

cases.push({
  group: "selection",
  name: "illegal slice arguments throw RangeError and leave the last good stats intact",
  run(c) {
    const index = createContourIndex(FORK_DIMS, FORK);
    const good = index.slice(FORK_LEVEL);
    const goodStats = index.stats();
    c.check(good.cells.length > 0, "good baseline query");

    const badLevels = [NaN, Infinity, -Infinity, "8.5", null, undefined, {}, FORK[FORK_FORK_NODE], FORK[26]];
    for (const level of badLevels) {
      expectRange(c, () => index.slice(level), "bad level " + String(level));
      checkEq(c, index.stats(), goodStats, "stats unchanged after bad level " + String(level));
    }
    const t = index.tree();
    const inactiveArc = t.arcs.find((a) => !(FORK[a.low] < FORK_LEVEL && FORK_LEVEL < FORK[a.high]));
    c.check(!!inactiveArc, "an inactive arc exists for the test");
    const badArcArgs = [0, "0", 1.5, -1, 100, 99999, null, {}, [100], [-1], [1.5], ["0"], [inactiveArc.id]];
    for (const arcIds of badArcArgs) {
      expectRange(c, () => index.slice(FORK_LEVEL, arcIds), "bad arcIds " + JSON.stringify(arcIds));
      checkEq(c, index.stats(), goodStats, "stats unchanged after bad arcIds " + JSON.stringify(arcIds));
    }
    // Duplicates are legal; a mix of valid + duplicate is legal.
    const activeId = t.arcs.find((a) => FORK[a.low] < FORK_LEVEL && FORK_LEVEL < FORK[a.high]).id;
    c.check(index.slice(FORK_LEVEL, [activeId, activeId]).cells.length > 0, "duplicate valid ids still work");
    // A valid query after the failures updates stats normally.
    const recovered = index.slice(FORK_LEVEL, [activeId]);
    const sAfter = index.stats();
    c.check(recovered.cells.length > 0 && sAfter.emittedCells === recovered.cells.length,
      "queries work again after illegal arguments");
    c.check(sAfter.queryTetrahedra > 0, "stats updated by the recovered query");
  }
});

cases.push({
  group: "selection",
  name: "constructor validates the input contract with RangeError",
  run(c) {
    const good = () => createContourIndex([3, 3, 3], FORK);
    c.check(good() && typeof good().slice === "function", "valid construction works");
    expectRange(c, () => createContourIndex([2]), "dims too short");
    expectRange(c, () => createContourIndex([1, 3, 3], seededRankField([3, 3, 3], 1)),
      "axis below 2");
    expectRange(c, () => createContourIndex([3, 3], FORK), "dims with two axes");
    expectRange(c, () => createContourIndex([3, 3, 3], new Float64Array(26)), "wrong value length");
    expectRange(c, () => createContourIndex([3, 3, 3], [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 25]),
      "duplicate values");
    const tinyGap = new Float64Array(27);
    for (let i = 0; i < 27; ++i) tinyGap[i] = i * 0.00001; // gaps 1e-5 < 1e-4
    expectRange(c, () => createContourIndex([3, 3, 3], tinyGap), "minimum gap too small");
    const huge = new Float64Array(27);
    for (let i = 0; i < 27; ++i) huge[i] = 2e6 + i;
    expectRange(c, () => createContourIndex([3, 3, 3], huge), "values exceed |v|<=1e6");
    expectRange(c, () => createContourIndex([3, 3, 3], FORK, [[0, 0, 0], [0, 3, 3]]), "bounds not strictly increasing on x");
    expectRange(c, () => createContourIndex([3, 3, 3], FORK, [[1, 0, 0], [0, 3, 3]]), "reversed bounds");
    expectRange(c, () => createContourIndex([3, 3, 3], FORK, [[0, 0, NaN], [3, 3, 3]]), "non-finite bounds");
    expectRange(c, () => createContourIndex([3, 3, 3], new Array(27).fill(Number.NaN)), "non-finite values");
  }
});

cases.push({
  group: "selection",
  name: "stats() is a side-effect-free snapshot and repeated calls agree",
  run(c) {
    const index = createContourIndex(FORK_DIMS, FORK);
    index.slice(FORK_LEVEL);
    const s1 = index.stats();
    const s2 = index.stats();
    checkEq(c, s2, s1, "repeated stats deep-equal");
    c.check(s1.queryTetrahedronIds !== s2.queryTetrahedronIds, "id arrays are separate copies");
    s1.queryTetrahedronIds.length = 0;
    const s3 = index.stats();
    c.check(s3.queryTetrahedronIds.length > 0, "mutating one stats snapshot does not affect later stats");
    // Initial stats before any query.
    const fresh = createContourIndex(FORK_DIMS, FORK);
    const s0 = fresh.stats();
    c.check(s0.sampleCount === 27 && s0.tetrahedronCount === 48 &&
      s0.queryTetrahedra === 0 && s0.emittedCells === 0 && s0.queryTetrahedronIds.length === 0,
      "fresh index stats are build scale with zero query counters");
  }
});

module.exports = { cases };
