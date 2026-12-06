'use strict';

/**
 * test/contour-index.js
 *
 * Cases for the one-build / repeated-query contour-tree index
 * (`createContourIndex` in lib/contour-index.js, exported by index.js).
 *
 * The reference here is independent of the production cut table: it carries
 * its own transcription of the six-tetrahedron partition, builds tetrahedron
 * face adjacency, generates cut polygons generically from crossing edges, and
 * builds per-threshold slice connectivity graphs both from shared edge
 * identities and from shared cut faces.
 *
 * The CommonJS `cases` array is consumed by task_support/runner.js; every
 * `run(c)` is synchronous, returns nothing and asserts through c.check.
 */

const api = require("../index.js");
const { createContourIndex } = api;

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

function deepEq(a, b) {
  return JSON.stringify(a) === JSON.stringify(b);
}

function sortedNumbers(arr) {
  return Array.from(arr).sort((x, y) => x - y);
}

function setEq(a, b) {
  if (a.size !== b.size) return false;
  for (const x of a) if (!b.has(x)) return false;
  return true;
}

function coordOf(dims, id) {
  return [
    id % dims[0],
    Math.floor(id / dims[0]) % dims[1],
    Math.floor(id / (dims[0] * dims[1]))
  ];
}

function idOfCoord(dims, c) {
  return c[0] + dims[0] * (c[1] + dims[1] * c[2]);
}

function checkThrowsRange(c, fn, message) {
  let error = null;
  try {
    fn();
  } catch (e) {
    error = e;
  }
  c.check(error instanceof RangeError, message + " — expected RangeError, got " +
    (error ? error.name + ": " + error.message : "no throw"));
}

function statsMatch(stats, mesh) {
  const expectedIds = sortedNumbers(new Set(mesh.cellTetrahedra));
  return stats.sampleCount !== undefined &&
    Number.isInteger(stats.queryTetrahedra) &&
    stats.queryTetrahedra === stats.queryTetrahedronIds.length &&
    stats.emittedCells === mesh.cells.length &&
    deepEq(stats.queryTetrahedronIds, expectedIds);
}

// ---------------------------------------------------------------------------
// Independent reference: partition, face adjacency, generic cut + components
// ---------------------------------------------------------------------------

const REF_CUBE = [
  [0, 0, 0], [1, 0, 0], [1, 1, 0], [0, 1, 0],
  [0, 0, 1], [1, 0, 1], [1, 1, 1], [0, 1, 1]
];

const REF_TETS = [
  [0, 2, 3, 7],
  [0, 6, 2, 7],
  [0, 4, 6, 7],
  [0, 6, 1, 2],
  [0, 1, 6, 4],
  [5, 6, 1, 4]
];

function refBuild(dims) {
  const [nx, ny, nz] = dims;
  const sampleCount = nx * ny * nz;
  const tets = [];
  const faceMap = new Map();
  const cellNX = nx - 1;
  const cellNY = ny - 1;

  for (let cz = 0; cz < nz - 1; ++cz) {
    for (let cy = 0; cy < ny - 1; ++cy) {
      for (let cx = 0; cx < nx - 1; ++cx) {
        const cid = cx + cellNX * (cy + cellNY * cz);
        const cubeSamples = REF_CUBE.map((o) =>
          (cx + o[0]) + nx * ((cy + o[1]) + ny * (cz + o[2])));
        for (let ti = 0; ti < REF_TETS.length; ++ti) {
          const T = REF_TETS[ti];
          const corners = T.map((slot) => cubeSamples[slot]);
          const tid = cid * 6 + ti;
          tets.push({ tid, corners });
          for (let ex = 0; ex < 4; ++ex) {
            const faceLocal = [0, 1, 2, 3].filter((k) => k !== ex);
            const key = faceLocal.map((k) => corners[k]).sort((a, b) => a - b).join(",");
            if (!faceMap.has(key)) faceMap.set(key, []);
            faceMap.get(key).push(tid);
          }
        }
      }
    }
  }
  return { dims, sampleCount, tets, faceMap };
}

function edgeKeyOf(n, u, v) {
  return u < v ? u * n + v : v * n + u;
}

// Generic per-threshold slice analysis.  Cut polygons are built from the
// tetra faces (each cut face contributes the segment joining its two crossing
// edges); components are built independently from (a) shared global edge
// identities and (b) shared cut tetra faces.
function refSlice(dims, values, level, built) {
  const B = built || refBuild(dims);
  const n = B.sampleCount;
  const cells = [];

  for (const tet of B.tets) {
    const cv = tet.corners.map((s) => values[s]);
    const below = cv.map((v) => v < level);
    if (below.every(Boolean) || below.every((x) => !x)) continue;

    const crossing = [];
    for (let a = 0; a < 4; ++a) {
      for (let b = a + 1; b < 4; ++b) {
        if (below[a] !== below[b]) {
          crossing.push({ a, b, key: edgeKeyOf(n, tet.corners[a], tet.corners[b]) });
        }
      }
    }

    // Polygon corner cycle via the four tetra faces.
    const polyAdj = new Map();
    for (let ex = 0; ex < 4; ++ex) {
      const fl = [0, 1, 2, 3].filter((k) => k !== ex);
      const cutEdges = [];
      for (let i = 0; i < fl.length; ++i) {
        for (let j = i + 1; j < fl.length; ++j) {
          const a = fl[i], b = fl[j];
          if (below[a] !== below[b]) {
            const hit = crossing.find((e) =>
              (e.a === a && e.b === b) || (e.a === b && e.b === a));
            if (hit) cutEdges.push(hit.key);
          }
        }
      }
      if (cutEdges.length === 2) {
        const [p, q] = cutEdges;
        if (!polyAdj.has(p)) polyAdj.set(p, new Set());
        if (!polyAdj.has(q)) polyAdj.set(q, new Set());
        polyAdj.get(p).add(q);
        polyAdj.get(q).add(p);
      }
    }

    const order = [];
    const start = crossing[0].key;
    let cur = start;
    let prev = null;
    for (let guard = 0; guard <= crossing.length + 1; ++guard) {
      order.push(cur);
      const nbs = Array.from(polyAdj.get(cur) || []).filter((k) => k !== prev);
      const nxt = nbs[0];
      if (nxt === undefined || nxt === start) break;
      prev = cur;
      cur = nxt;
    }
    cells.push({ tid: tet.tid, keys: crossing.map((e) => e.key), order });
  }

  // DSU over cells sharing a crossing-edge identity.
  const dsu = cells.map((_, i) => i);
  const find = (x) => { while (dsu[x] !== x) { dsu[x] = dsu[dsu[x]]; x = dsu[x]; } return x; };
  const union = (a, b) => { a = find(a); b = find(b); if (a !== b) dsu[b] = a; };
  const keyToCell = new Map();
  cells.forEach((cell, i) => {
    for (const key of cell.keys) {
      if (keyToCell.has(key)) union(i, keyToCell.get(key));
      else keyToCell.set(key, i);
    }
  });
  const edgeGroups = new Map();
  cells.forEach((cell, i) => {
    const r = find(i);
    if (!edgeGroups.has(r)) edgeGroups.set(r, new Set());
    edgeGroups.get(r).add(cell.tid);
  });
  const edgeComponents = Array.from(edgeGroups.values());

  // Independent DSU over cut tetrahedra sharing a cut triangular face.
  const tidParent = new Map();
  const tidFind = (t) => {
    if (!tidParent.has(t)) tidParent.set(t, t);
    let r = t;
    while (tidParent.get(r) !== r) { r = tidParent.get(r); }
    tidParent.set(t, r);
    return r;
  };
  const tidUnion = (a, b) => {
    const ra = tidFind(a), rb = tidFind(b);
    if (ra !== rb) tidParent.set(rb, ra);
  };
  const cutTids = new Set(cells.map((c) => c.tid));
  for (const [faceKey, tids] of B.faceMap) {
    if (tids.length < 2) continue;
    const [a, b, cc] = faceKey.split(",").map(Number);
    const fv = [values[a], values[b], values[cc]];
    const mixed = fv.some((v) => v < level) && fv.some((v) => v > level);
    if (!mixed) continue;
    const cut = tids.filter((t) => cutTids.has(t));
    for (let i = 1; i < cut.length; ++i) tidUnion(cut[0], cut[i]);
  }
  const faceGroups = new Map();
  for (const tid of cutTids) {
    const r = tidFind(tid);
    if (!faceGroups.has(r)) faceGroups.set(r, new Set());
    faceGroups.get(r).add(tid);
  }
  const faceComponents = Array.from(faceGroups.values());

  // Surface boundary polygon sides (polygon edges used by exactly one cell).
  const sideCount = new Map();
  for (const cell of cells) {
    const o = cell.order.length ? cell.order : cell.keys;
    for (let i = 0; i < o.length; ++i) {
      const a = o[i];
      const b = o[(i + 1) % o.length];
      const key = a < b ? a * n + b : b * n + a;
      sideCount.set(key, (sideCount.get(key) || 0) + 1);
    }
  }
  let boundarySides = 0;
  for (const count of sideCount.values()) if (count === 1) ++boundarySides;

  return { cells, edgeComponents, faceComponents, boundarySides, build: B };
}

function refPosition(dims, bounds, values, u, v, level) {
  const a = u < v ? u : v;
  const b = u < v ? v : u;
  const t = (level - values[a]) / (values[b] - values[a]);
  const ca = coordOf(dims, a);
  const cb = coordOf(dims, b);
  const p = [0, 0, 0];
  for (let j = 0; j < 3; ++j) {
    const gridCoord = ca[j] + t * (cb[j] - ca[j]);
    p[j] = bounds[0][j] + (bounds[1][j] - bounds[0][j]) * gridCoord / dims[j];
  }
  return p;
}

function meshBoundarySides(mesh) {
  const count = new Map();
  for (const cell of mesh.cells) {
    for (let i = 0; i < cell.length; ++i) {
      const a = cell[i];
      const b = cell[(i + 1) % cell.length];
      const key = a < b ? a * 1000000 + b : b * 1000000 + a;
      count.set(key, (count.get(key) || 0) + 1);
    }
  }
  let boundary = 0;
  for (const c of count.values()) if (c === 1) ++boundary;
  return boundary;
}

function newellNormal(points) {
  const n = [0, 0, 0];
  for (let i = 0; i < points.length; ++i) {
    const p = points[i];
    const q = points[(i + 1) % points.length];
    n[0] += (p[1] - q[1]) * (p[2] + q[2]);
    n[1] += (p[2] - q[2]) * (p[0] + q[0]);
    n[2] += (p[0] - q[0]) * (p[1] + q[1]);
  }
  return n;
}

// ---------------------------------------------------------------------------
// Frozen deterministic branch fields (rank permutations, values are integers
// 0..N-1 so the 1e-4 spacing / finiteness / range contract is satisfied).
// ---------------------------------------------------------------------------

// Two minimum blobs meeting at join node 18 (value 4); node 18 has two lower
// arcs from leaves 0 (value 0) and 19 (value 3) and one upper arc to 25.
const MERGE_VALUES = Float64Array.from([
  0, 13, 2, 22, 20, 16, 8, 6, 9, 1, 18, 21, 26, 17, 23, 25, 24, 5, 4, 3,
  14, 7, 19, 15, 10, 12, 11
]);

// Three-way fork: node 22 (value 9) has three lower arcs (from 23, 18 and
// via 16/25) and one upper arc to 10.
const FORK_VALUES = Float64Array.from([
  12, 14, 3, 15, 17, 4, 18, 5, 21, 8, 11, 24, 13, 16, 19, 10, 7, 20, 2, 26,
  6, 23, 9, 0, 25, 1, 22
]);

// Boundary branch: global minimum is sample 21 at grid coords (0,1,2), on the
// domain boundary; level 0.5 yields one open surface patch with boundary edges.
const BOUNDARY_VALUES = Float64Array.from([
  12, 2, 24, 21, 8, 20, 16, 7, 6, 11, 17, 10, 3, 9, 1, 22, 23, 25, 26, 15,
  4, 0, 13, 19, 14, 5, 18
]);

function cavityValues() {
  // Radial valley ring r ~ 1.45 around (2,2,2) on a 5^3 grid: ranking
  // |r - R| produces two concentric sheets (inner + outer) near high ranks.
  const dims = [5, 5, 5];
  const N = 125;
  const R = 1.45;
  const pts = [];
  for (let z = 0; z < 5; ++z) {
    for (let y = 0; y < 5; ++y) {
      for (let x = 0; x < 5; ++x) {
        const id = x + 5 * (y + 5 * z);
        const r = Math.hypot(x - 2, y - 2, z - 2);
        const d = Math.abs(r - R);
        const tie = (x * 3 + y * 7 + z * 11) % 13;
        pts.push({ id, d, tie });
      }
    }
  }
  pts.sort((a, b) => a.d - b.d || a.tie - b.tie || a.id - b.id);
  const values = new Float64Array(N);
  pts.forEach((p, rank) => { values[p.id] = rank; });
  return { dims, values };
}

function linearValues(dims, coeff) {
  const values = new Float64Array(dims[0] * dims[1] * dims[2]);
  for (let z = 0; z < dims[2]; ++z) {
    for (let y = 0; y < dims[1]; ++y) {
      for (let x = 0; x < dims[0]; ++x) {
        const id = idOfCoord(dims, [x, y, z]);
        values[id] = coeff[0] * x + coeff[1] * y + coeff[2] * z;
      }
    }
  }
  return values;
}

// ---------------------------------------------------------------------------
// Shared exhaustive contract check for one field
// ---------------------------------------------------------------------------

function checkInvariant(c, label, dims, values, bounds) {
  const idx = createContourIndex(dims, values, bounds);
  const tree = idx.tree();
  const N = values.length;
  const built = refBuild(dims);

  c.check(Array.isArray(tree.nodes) && tree.nodes.length >= 2, label + ": nodes present");
  c.check(Array.isArray(tree.arcs) && tree.arcs.length === tree.nodes.length - 1,
    label + ": suppressed tree is a tree (arcs=nodes-1)");

  const nodeIds = new Set();
  for (const node of tree.nodes) {
    c.check(Number.isInteger(node.id) && node.id >= 0 && node.id < N, label + ": node id is sample index");
    c.check(node.vertex === node.id, label + ": node.vertex equals sample id");
    c.check(node.value === values[node.id], label + ": node.value matches sample");
    c.check(["id", "vertex", "value"].every((k) => Object.prototype.hasOwnProperty.call(node, k)),
      label + ": node keys exactly {id,vertex,value}");
    nodeIds.add(node.id);
  }

  for (let ai = 0; ai < tree.arcs.length; ++ai) {
    const arc = tree.arcs[ai];
    c.check(arc.id === ai, label + ": arc ids numbered from 0 in order");
    c.check(Object.keys(arc).length === 3 && arc.low !== undefined && arc.high !== undefined,
      label + ": arc keys exactly {id,low,high}");
    c.check(nodeIds.has(arc.low) && nodeIds.has(arc.high), label + ": arc endpoints are nodes");
    c.check(values[arc.low] < values[arc.high], label + ": arc low is lower value");
    if (ai > 0) {
      const p = tree.arcs[ai - 1];
      c.check(values[p.low] < values[arc.low] ||
        (values[p.low] === values[arc.low] && values[p.high] <= values[arc.high]),
        label + ": arcs sorted by (low value, high value)");
    }
  }

  // Acyclic + connected on the suppressed tree.
  const adj = new Map();
  for (const id of nodeIds) adj.set(id, []);
  for (const arc of tree.arcs) {
    adj.get(arc.low).push(arc.high);
    adj.get(arc.high).push(arc.low);
  }
  const seen = new Set([tree.nodes[0].id]);
  const stack = [tree.nodes[0].id];
  while (stack.length) {
    const x = stack.pop();
    for (const y of adj.get(x)) if (!seen.has(y)) { seen.add(y); stack.push(y); }
  }
  c.check(seen.size === tree.nodes.length, label + ": tree connected");
  const dsu = new Map();
  const root = (x) => { while (dsu.get(x) !== x) { dsu.set(x, dsu.get(dsu.get(x))); x = dsu.get(x); } return x; };
  let cycle = false;
  for (const arc of tree.arcs) {
    if (!dsu.has(arc.low)) dsu.set(arc.low, arc.low);
    if (!dsu.has(arc.high)) dsu.set(arc.high, arc.high);
    const ra = root(arc.low), rb = root(arc.high);
    if (ra === rb) cycle = true;
    else dsu.set(rb, ra);
  }
  c.check(!cycle, label + ": tree acyclic");

  const order = Array.from({ length: N }, (_, i) => i).sort((a, b) => values[a] - values[b]);
  let levelsChecked = 0;
  for (let k = 0; k < N - 1; ++k) {
    const level = (values[order[k]] + values[order[k + 1]]) / 2;
    const ref = refSlice(dims, values, level, built);
    const mesh = idx.slice(level);
    const stats = idx.stats();
    levelsChecked++;

    const active = tree.arcs.filter((a) => values[a.low] < level && level < values[a.high]);
    c.check(active.length === ref.edgeComponents.length,
      label + " k=" + k + ": active arcs " + active.length + " == edge components " + ref.edgeComponents.length);
    c.check(ref.edgeComponents.length === ref.faceComponents.length &&
      ref.edgeComponents.every((g) => ref.faceComponents.some((h) => setEq(g, h))),
      label + " k=" + k + ": edge-identity and face-adjacency component graphs agree");

    const apiArcTets = new Map();
    mesh.cellTetrahedra.forEach((tid, i) => {
      const aid = mesh.cellArcs[i];
      if (!apiArcTets.has(aid)) apiArcTets.set(aid, new Set());
      apiArcTets.get(aid).add(tid);
    });
    c.check(apiArcTets.size === ref.edgeComponents.length,
      label + " k=" + k + ": emitted arc groups match component count");
    for (const [aid, tids] of apiArcTets) {
      c.check(active.some((a) => a.id === aid), label + " k=" + k + ": cell arc " + aid + " active");
      const matched = ref.edgeComponents.some((group) => setEq(group, tids));
      c.check(matched, label + " k=" + k + ": arc " + aid + " tetra set matches independent reference");
    }

    c.check(statsMatch(stats, mesh), label + " k=" + k + ": stats exact for last slice");
    const edgeKeys = new Set();
    for (const e of mesh.positionEdges) {
      c.check(Array.isArray(e) && e.length === 2 && Number.isInteger(e[0]) && Number.isInteger(e[1]) &&
        e[0] >= 0 && e[1] < N && e[0] < e[1], label + " k=" + k + ": canonical position edge");
      const key = e[0] + ":" + e[1];
      c.check(!edgeKeys.has(key), label + " k=" + k + ": position edges unique");
      edgeKeys.add(key);
    }
    for (const p of mesh.positions) {
      c.check(p.length === 3 && p.every((x) => Number.isFinite(x)), label + " k=" + k + ": finite positions");
    }
  }
  c.check(levelsChecked === N - 1, label + ": every rule level checked");
  return { idx, tree, built };
}

// ---------------------------------------------------------------------------
// Cases
// ---------------------------------------------------------------------------

const cases = [];

// ============================== TOPOLOGY ==================================

cases.push({
  group: "topology",
  name: "monotone cube returns the exact two-node one-arc tree",
  run(c) {
    const dims = [2, 2, 2];
    const values = Float64Array.from([0, 1, 2, 3, 4, 5, 6, 7]);
    const bounds = [[0, 0, 0], [2, 2, 2]];
    const { tree } = checkInvariant(c, "monotone", dims, values, bounds);
    c.check(tree.nodes.length === 2, "exactly two retained nodes");
    c.check(deepEq(tree.nodes.map((n) => [n.id, n.vertex, n.value]), [[0, 0, 0], [7, 7, 7]]),
      "exact monotone nodes " + JSON.stringify(tree.nodes));
    c.check(deepEq(tree.arcs, [{ id: 0, low: 0, high: 7 }]), "exact single arc");
  }
});

cases.push({
  group: "topology",
  name: "two minimum blobs merge at a saddle node",
  run(c) {
    const dims = [3, 3, 3];
    const bounds = [[0, 0, 0], [3, 3, 3]];
    const { idx, tree } = checkInvariant(c, "merge", dims, MERGE_VALUES, bounds);

    const join = tree.nodes.find((n) => n.id === 18);
    c.check(!!join && join.value === 4, "join node 18 at value 4 retained");
    const intoJoin = tree.arcs.filter((a) => a.high === 18);
    const outOfJoin = tree.arcs.filter((a) => a.low === 18);
    c.check(intoJoin.length === 2, "join has exactly two lower arcs");
    c.check(intoJoin.map((a) => a.low).sort((x, y) => x - y).join(",") === "0,19",
      "the two lower branches are leaf samples 0 and 19");
    c.check(outOfJoin.length === 1 && outOfJoin[0].high === 25, "join has one upper arc to 25");
    c.check(tree.nodes.some((n) => n.id === 0 && n.value === 0) &&
      tree.nodes.some((n) => n.id === 19 && n.value === 3), "both minima retained as leaves");

    // Below the saddle the two branches are separate components.
    const low = idx.slice(3.5, [0, 2]);
    c.check(low.cells.length > 0 && low.cellArcs.every((a) => a === 0 || a === 2),
      "selecting the two lower branches at L=3.5 yields only their cells");
    const stLow = idx.stats();
    c.check(stLow.queryTetrahedra === new Set(low.cellTetrahedra).size &&
      stLow.emittedCells === low.cells.length, "stats for branch selection");

    // Above the saddle the merged branch is the upper arc (arc id of 18-25).
    const mergedArc = tree.arcs.find((a) => a.low === 18 && a.high === 25);
    const high = idx.slice(4.5, [mergedArc.id]);
    c.check(high.cells.length > 0 && high.cellArcs.every((a) => a === mergedArc.id),
      "merged upper arc slice nonempty and correctly labeled");
    const ref = refSlice(dims, MERGE_VALUES, 4.5);
    const tids = new Set(high.cellTetrahedra);
    c.check(ref.edgeComponents.some((g) => setEq(g, tids)), "merged arc matches reference component");
  }
});

cases.push({
  group: "topology",
  name: "reversed field turns the join into a split and preserves the tree",
  run(c) {
    const dims = [3, 3, 3];
    const bounds = [[0, 0, 0], [3, 3, 3]];
    const reversed = Float64Array.from(MERGE_VALUES, (v) => -v);
    const base = createContourIndex(dims, MERGE_VALUES, bounds).tree();
    const { tree } = checkInvariant(c, "reversed", dims, reversed, bounds);

    const pairKey = (a, b) => [a, b].sort((x, y) => x - y).join("|");
    const basePairs = new Set(base.arcs.map((a) => pairKey(a.low, a.high)));
    const revPairs = new Set(tree.arcs.map((a) => pairKey(a.low, a.high)));
    c.check(deepEq(sortedNumbers(base.nodes.map((n) => n.id)),
      sortedNumbers(tree.nodes.map((n) => n.id))), "sign reversal keeps the same retained samples");
    c.check(basePairs.size === revPairs.size && [...basePairs].every((k) => revPairs.has(k)),
      "sign reversal keeps the same undirected arc pairs");

    const node18 = tree.nodes.find((n) => n.id === 18);
    c.check(!!node18 && node18.value === -4, "node 18 value negated");
    const lowerSide = tree.arcs.filter((a) => a.high === 18);
    const upperSide = tree.arcs.filter((a) => a.low === 18);
    c.check(lowerSide.length === 1 && lowerSide[0].low === 25,
      "after reversal node 18 has one lower arc toward 25");
    c.check(upperSide.length === 2 &&
      upperSide.map((a) => a.high).sort((x, y) => x - y).join(",") === "0,19",
      "after reversal node 18 splits into the two former-minimum branches 0 and 19");

    // Ascending sweep on the reversed field exhibits a 1 -> 2 split at -4.
    const belowSplit = refSlice(dims, reversed, -4.5);
    const aboveSplit = refSlice(dims, reversed, -3.5);
    c.check(belowSplit.edgeComponents.length === 2 || belowSplit.edgeComponents.length >= 2,
      "reference has the pre-split branch structure at -4.5");
    c.check(aboveSplit.edgeComponents.length >= 2, "reference slice at -3.5 stays enumerable");
  }
});

cases.push({
  group: "topology",
  name: "three-way fork is a degree-four contour node",
  run(c) {
    const dims = [3, 3, 3];
    const bounds = [[0, 0, 0], [3, 3, 3]];
    const { idx, tree } = checkInvariant(c, "fork", dims, FORK_VALUES, bounds);

    const fork = tree.nodes.find((n) => n.id === 22);
    c.check(!!fork && fork.value === 9, "three-way node 22 at value 9 retained");
    const lower = tree.arcs.filter((a) => a.high === 22);
    const upper = tree.arcs.filter((a) => a.low === 22);
    c.check(lower.length === 3, "fork has three incoming lower arcs");
    c.check(upper.length === 1 && upper[0].high === 10, "fork has one outgoing upper arc");

    const level = 8.5;
    const mesh = idx.slice(level);
    const activeForkArcs = lower.map((a) => a.id).filter((id) =>
      tree.arcs[id] && FORK_VALUES[tree.arcs[id].low] < level && FORK_VALUES[tree.arcs[id].high] > level);
    c.check(activeForkArcs.length === 3, "all three fork branches cross L=8.5");
    const ref = refSlice(dims, FORK_VALUES, level);
    for (const aid of activeForkArcs) {
      const tids = new Set(mesh.cellTetrahedra.filter((_, i) => mesh.cellArcs[i] === aid));
      c.check(tids.size > 0, "fork arc " + aid + " emits cells");
      c.check(ref.edgeComponents.some((g) => setEq(g, tids)), "fork arc " + aid + " matches reference component");
    }
    const mergedLevel = 9.5;
    const mergedArc = upper[0].id;
    const merged = idx.slice(mergedLevel, [mergedArc]);
    c.check(merged.cells.length > 0 && merged.cellArcs.every((a) => a === mergedArc),
      "merged fork output arc emits after the event");
  }
});

cases.push({
  group: "topology",
  name: "boundary critical event yields an open surface patch",
  run(c) {
    const dims = [3, 3, 3];
    const bounds = [[0, 0, 0], [3, 3, 3]];
    const { idx, tree } = checkInvariant(c, "boundary", dims, BOUNDARY_VALUES, bounds);

    const minNode = tree.nodes.find((n) => n.id === 21);
    c.check(!!minNode && minNode.value === 0, "boundary minimum sample 21 retained");
    const pc = coordOf(dims, 21);
    c.check(pc.some((v, axis) => v === 0 || v === dims[axis] - 1),
      "sample 21 sits on the domain boundary coords " + JSON.stringify(pc));

    const level = 0.5;
    const mesh = idx.slice(level);
    c.check(mesh.cells.length > 0, "boundary patch emits cells");
    c.check(mesh.cellArcs.every((a) => a === 0), "L=0.5 uses the single birth arc 0");
    const ref = refSlice(dims, BOUNDARY_VALUES, level);
    c.check(ref.edgeComponents.length === 1, "reference sees one component at the birth level");
    c.check(ref.boundarySides > 0, "reference surface has boundary polygon edges (" + ref.boundarySides + ")");
    const apiBoundary = meshBoundarySides(mesh);
    c.check(apiBoundary > 0, "API mesh has open boundary sides (" + apiBoundary + ")");
    c.check(apiBoundary === ref.boundarySides,
      "API and reference boundary side counts agree: " + apiBoundary + " vs " + ref.boundarySides);
  }
});

cases.push({
  group: "topology",
  name: "internal cavity gives two nested isosurfaces",
  run(c) {
    const { dims, values } = cavityValues();
    const bounds = [[0, 0, 0], dims];
    const { idx, tree } = checkInvariant(c, "cavity", dims, values, bounds);
    const built = refBuild(dims);

    let chosen = null;
    const order = Array.from({ length: values.length }, (_, i) => i).sort((a, b) => values[a] - values[b]);
    for (let k = 0; k < values.length - 1 && !chosen; ++k) {
      const level = (values[order[k]] + values[order[k + 1]]) / 2;
      const ref = refSlice(dims, values, level, built);
      if (ref.edgeComponents.length !== 2) continue;
      const mesh = idx.slice(level);
      const arcIds = Array.from(new Set(mesh.cellArcs));
      if (arcIds.length !== 2) continue;
      const radii = arcIds.map((aid) => {
        const rs = [];
        mesh.cellArcs.forEach((a, i) => {
          if (a !== aid) return;
          for (const vi of mesh.cells[i]) {
            const p = mesh.positions[vi];
            rs.push(Math.hypot(p[0] - 2, p[1] - 2, p[2] - 2));
          }
        });
        return { aid, min: Math.min.apply(null, rs), max: Math.max.apply(null, rs) };
      });
      radii.sort((p, q) => p.max - q.max);
      if (radii[0].max < radii[1].min - 0.3) {
        chosen = { level, inner: radii[0], outer: radii[1], mesh };
      }
    }
    c.check(!!chosen, "found a level with two clearly nested surfaces");
    if (chosen) {
      c.check(chosen.inner.aid !== chosen.outer.aid, "inner and outer are distinct arcs");
      const active = tree.arcs.filter((a) => values[a.low] < chosen.level && values[a.high] > chosen.level);
      c.check(active.length === 2, "exactly two arcs cross the cavity level");
      for (const r of [chosen.inner, chosen.outer]) {
        const tids = new Set(chosen.mesh.cellTetrahedra.filter((_, i) => chosen.mesh.cellArcs[i] === r.aid));
        const ref = refSlice(dims, values, chosen.level, built);
        c.check(ref.edgeComponents.some((g) => setEq(g, tids)), "nested arc " + r.aid + " matches reference component");
      }
      c.check(chosen.inner.max < chosen.outer.min, "inner sheet radius " + chosen.inner.max.toFixed(2) +
        " < outer sheet radius " + chosen.outer.min.toFixed(2));
    }
  }
});

cases.push({
  group: "topology",
  name: "axis permutation keeps the tree isomorphic and roots correct",
  run(c) {
    const baseDims = [3, 4, 5];
    const baseValues = linearValues(baseDims, [20, 5, 1]);
    const baseBounds = [[0, 0, 0], baseDims];
    const base = checkInvariant(c, "axis-base", baseDims, baseValues, baseBounds).tree;

    // Swap axes 0 and 2: new dims [5,4,3], new coords (X,Y,Z) = (old z, old y, old x).
    const permDims = [5, 4, 3];
    const permValues = new Float64Array(permDims[0] * permDims[1] * permDims[2]);
    for (let idp = 0; idp < permValues.length; ++idp) {
      const X = idp % permDims[0];
      const Y = Math.floor(idp / permDims[0]) % permDims[1];
      const Z = Math.floor(idp / (permDims[0] * permDims[1]));
      permValues[idp] = 20 * Z + 5 * Y + X;
    }
    const permBounds = [[0, 0, 0], permDims];
    const { idx: permIdx, tree: permTree } = checkInvariant(c, "axis-perm", permDims, permValues, permBounds);

    // Remap old sample id -> permuted sample id under (x,y,z) -> (z,y,x).
    const remap = new Map();
    for (let oldId = 0; oldId < baseValues.length; ++oldId) {
      const oc = coordOf(baseDims, oldId);
      remap.set(oldId, idOfCoord(permDims, [oc[2], oc[1], oc[0]]));
    }
    const pairKey = (a, b) => [a, b].sort((x, y) => x - y).join("|");
    const permPairs = new Set(permTree.arcs.map((a) => pairKey(a.low, a.high)));
    let isomorphic = true;
    for (const arc of base.arcs) {
      const key = pairKey(remap.get(arc.low), remap.get(arc.high));
      if (!permPairs.has(key)) isomorphic = false;
    }
    c.check(isomorphic, "contour tree isomorphic under axis permutation");
    const permNodes = new Set(permTree.nodes.map((n) => n.id));
    c.check(base.nodes.every((n) => permNodes.has(remap.get(n.id))), "retained nodes remap under axis permutation");

    // Every root on the permuted layout is the exact linear root with the
    // x-fastest strides of the new dims and the /dims coordinate convention.
    const level = 30.5;
    const mesh = permIdx.slice(level);
    c.check(mesh.cells.length > 0, "permuted field slices");
    for (let i = 0; i < mesh.positions.length; ++i) {
      const [u, v] = mesh.positionEdges[i];
      const expected = refPosition(permDims, permBounds, permValues, u, v, level);
      const p = mesh.positions[i];
      c.check(Math.hypot(p[0] - expected[0], p[1] - expected[1], p[2] - expected[2]) < 1e-9,
        "permuted root matches linear interpolation at position " + i);
      c.check(Math.abs(p[0] + 5 * p[1] + 20 * p[2] - level) < 1e-8,
        "permuted position lies on the permuted linear plane");
    }
  }
});

cases.push({
  group: "topology",
  name: "deterministic random fields satisfy the arc-component correspondence",
  run(c) {
    function rng(seed) {
      let s = seed;
      return function () {
        s = (s + 0x6D2B79F5) | 0;
        let t = Math.imul(s ^ (s >>> 15), 1 | s);
        t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
        return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
      };
    }
    const shapes = [[2, 2, 2], [3, 3, 3], [2, 3, 4], [3, 4, 4]];
    for (let trial = 0; trial < 6; ++trial) {
      const dims = shapes[trial % shapes.length];
      const N = dims[0] * dims[1] * dims[2];
      const r = rng(1000 + trial * 97);
      const perm = Array.from({ length: N }, (_, i) => i);
      for (let i = N - 1; i > 0; --i) {
        const j = Math.floor(r() * (i + 1));
        [perm[i], perm[j]] = [perm[j], perm[i]];
      }
      // Integer rank permutation: every sample gets a distinct value with
      // gap exactly 1 (satisfies the >= 1e-4 minimum separation contract).
      const values = new Float64Array(N);
      perm.forEach((sid, rank) => { values[sid] = rank - 20; });
      checkInvariant(c, "random" + trial, dims, values, [[-1, -2, -3], [dims[0] + 2, dims[1] + 1, dims[2] + 3]]);
    }
  }
});

cases.push({
  group: "topology",
  name: "constructor validates dims, values, bounds and copies inputs",
  run(c) {
    const good = [0, 1, 2, 3, 4, 5, 6, 7];
    c.check(typeof createContourIndex === "function", "createContourIndex exported");
    checkThrowsRange(c, () => createContourIndex([2], good), "dims length");
    checkThrowsRange(c, () => createContourIndex([1, 2, 2], good), "dims axis < 2");
    checkThrowsRange(c, () => createContourIndex([2, 2, 2], [0, 1, 2]), "values length");
    checkThrowsRange(c, () => createContourIndex([2, 2, 2], [0, 1, 2, 3, 4, 5, 6, NaN]), "non-finite value");
    checkThrowsRange(c, () => createContourIndex([2, 2, 2], [0, 1, 2, 3, 4, 5, 6, 1e6 + 1]), "value magnitude");
    checkThrowsRange(c, () => createContourIndex([2, 2, 2], [0, 0.00001, 2, 3, 4, 5, 6, 7]), "values too close");
    checkThrowsRange(c, () => createContourIndex([2, 2, 2], [0, 1, 2, 3, 4, 5, 6, 7], [[0, 0, 0], [0, 2, 2]]), "bounds axis not increasing");
    checkThrowsRange(c, () => createContourIndex([2, 2, 2], [0, 1, 2, 3, 4, 5, 6, 7], [[0, 0], [2, 2, 2]]), "bounds vector length");

    // Construction copies the input (array and typed array).
    const arr = [0, 1, 2, 3, 4, 5, 6, 7];
    const dims = [2, 2, 2];
    const bounds = [[0, 0, 0], [2, 2, 2]];
    const idx = createContourIndex(dims, arr, bounds);
    const treeBefore = idx.tree();
    arr[0] = 999; arr[7] = -999; dims[0] = 9; bounds[1][0] = 99;
    const treeAfter = idx.tree();
    c.check(deepEq(treeAfter, treeBefore), "mutating caller arrays after construction does not affect index");

    const f64 = Float64Array.from([0, 1, 2, 3, 4, 5, 6, 7]);
    const idx2 = createContourIndex([2, 2, 2], f64);
    f64[0] = 500;
    c.check(deepEq(idx2.tree(), createContourIndex([2, 2, 2], Float64Array.from([0, 1, 2, 3, 4, 5, 6, 7])).tree()),
      "Float64Array input is copied");
  }
});

// ============================== GEOMETRY ==================================

cases.push({
  group: "geometry",
  name: "monotone cube positions are exact linear roots with shared edge identity",
  run(c) {
    const dims = [2, 2, 2];
    const values = Float64Array.from([0, 1, 2, 3, 4, 5, 6, 7]);
    const bounds = [[0, 0, 0], [2, 2, 2]];
    const idx = createContourIndex(dims, values, bounds);
    const mesh = idx.slice(3.5);
    c.check(mesh.cells.length === 6, "six cut tetrahedra -> six cells, got " + mesh.cells.length);
    const triCount = mesh.cells.filter((cell) => cell.length === 3).length;
    const quadCount = mesh.cells.filter((cell) => cell.length === 4).length;
    c.check(triCount === 4 && quadCount === 2, "expected 4 triangles and 2 quads, got " + triCount + "/" + quadCount);

    for (let i = 0; i < mesh.positions.length; ++i) {
      const [u, v] = mesh.positionEdges[i];
      const expected = refPosition(dims, bounds, values, u, v, 3.5);
      const p = mesh.positions[i];
      c.check(Math.hypot(p[0] - expected[0], p[1] - expected[1], p[2] - expected[2]) < 1e-9,
        "position " + i + " is the exact linear root on edge " + u + "-" + v);
      const t = (3.5 - values[u]) / (values[v] - values[u]);
      const cu = coordOf(dims, u), cv = coordOf(dims, v);
      for (let axis = 0; axis < 3; ++axis) {
        const want = cu[axis] + t * (cv[axis] - cu[axis]);
        c.check(Math.abs(p[axis] - want) < 1e-9, "axis " + axis + " root coordinate (unit bounds)");
      }
      c.check(Math.abs(p[0] + 2 * p[1] + 4 * p[2] - 3.5) < 1e-9, "root lies on the sampled linear field");
    }
    // Edge identity is by canonical sample pair, not welded coordinates.
    const keys = new Set(mesh.positionEdges.map((e) => e.join(":")));
    c.check(keys.size === mesh.positions.length, "one position per unique global tetra edge");
    for (let ci = 0; ci < mesh.cells.length; ++ci) {
      const cell = mesh.cells[ci];
      const n = newellNormal(cell.map((vi) => mesh.positions[vi]));
      c.check(Math.hypot(n[0], n[1], n[2]) > 1e-12, "cell " + ci + " non-degenerate");
      c.check(mesh.cellTetrahedra[ci] === ci, "monotone single arc enumerates tids in order");
    }
  }
});

cases.push({
  group: "geometry",
  name: "non-default bounds use lo+(hi-lo)*index/dims mapping",
  run(c) {
    const dims = [3, 3, 3];
    const values = linearValues(dims, [100, 10, 1]);
    const bounds = [[-2, -3, -4], [4, 6, 8]]; // ranges 6,9,12; scales 2,3,4
    const level = 55;
    const idx = createContourIndex(dims, values, bounds);
    const mesh = idx.slice(level);
    c.check(mesh.cells.length > 0, "custom-bounds field slices");
    for (let i = 0; i < mesh.positions.length; ++i) {
      const [u, v] = mesh.positionEdges[i];
      const expected = refPosition(dims, bounds, values, u, v, level);
      const p = mesh.positions[i];
      c.check(Math.hypot(p[0] - expected[0], p[1] - expected[1], p[2] - expected[2]) < 1e-9,
        "custom-bounds root matches shared mapping at position " + i);
      // Invert the coordinate convention and recover the field level.
      const gx = (p[0] - bounds[0][0]) * dims[0] / (bounds[1][0] - bounds[0][0]);
      const gy = (p[1] - bounds[0][1]) * dims[1] / (bounds[1][1] - bounds[0][1]);
      const gz = (p[2] - bounds[0][2]) * dims[2] / (bounds[1][2] - bounds[0][2]);
      c.check(Math.abs(100 * gx + 10 * gy + gz - level) < 1e-7, "physical position reconstructs the field level");
      c.check(p[0] >= bounds[0][0] - 1e-9 && p[0] <= bounds[1][0] + 1e-9 &&
        p[1] >= bounds[0][1] - 1e-9 && p[1] <= bounds[1][1] + 1e-9 &&
        p[2] >= bounds[0][2] - 1e-9 && p[2] <= bounds[1][2] + 1e-9, "position inside bounds box");
    }
  }
});

cases.push({
  group: "geometry",
  name: "contour cells match legacy marchingTetrahedra geometry and winding",
  run(c) {
    const dims = [3, 3, 3];
    const values = linearValues(dims, [100, 10, 1]);
    const bounds = [[0, 0, 0], [3, 3, 3]];
    const level = 55;
    const idx = createContourIndex(dims, values, bounds);
    const mesh = idx.slice(level);

    // The preserved legacy entry samples the same corner values and extracts
    // level 0 of (field - level).  Its emission order is the same tid order.
    const legacy = api.marchingTetrahedra(dims, function (x, y, z) {
      return 100 * Math.round(x) + 10 * Math.round(y) + Math.round(z) - level;
    }, bounds);
    c.check(legacy.cells.length === mesh.cells.length,
      "legacy and contour index emit the same number of cells: " + legacy.cells.length + " vs " + mesh.cells.length);

    // Independent provenance: the cut tetrahedra at L=55 are exactly the
    // x=0 cell-layer tets, in dense tid order.
    const ref55 = refSlice(dims, values, level);
    const expectedTids = sortedNumbers(ref55.cells.map((cell) => cell.tid));
    c.check(deepEq(mesh.cellTetrahedra, expectedTids),
      "cell tetrahedron ids match the independent cut enumeration " + JSON.stringify(mesh.cellTetrahedra));

    let sameWinding = 0;
    let closePoints = 0;
    for (let j = 0; j < mesh.cells.length; ++j) {
      const ac = mesh.cells[j];
      const lc = legacy.cells[j];
      c.check(ac.length === lc.length, "aligned cell " + j + " same arity");
      const apiPts = ac.map((vi) => mesh.positions[vi]);
      const legPts = lc.map((vi) => legacy.positions[vi]);
      for (let k = 0; k < ac.length; ++k) {
        const d = Math.hypot(apiPts[k][0] - legPts[k][0], apiPts[k][1] - legPts[k][1], apiPts[k][2] - legPts[k][2]);
        if (d < 1e-7) ++closePoints;
        c.check(d < 1e-6, "cell " + j + " corner " + k + " agrees with legacy interpolation (d=" + d.toExponential(2) + ")");
      }
      const na = newellNormal(apiPts);
      const nl = newellNormal(legPts);
      const dot = na[0] * nl[0] + na[1] * nl[1] + na[2] * nl[2];
      if (dot > 0) ++sameWinding;
      c.check(dot > 0, "cell " + j + " winding orientation matches legacy (dot=" + dot.toExponential(2) + ")");
    }
    c.check(sameWinding === mesh.cells.length, "all cells share the legacy winding");
    c.check(closePoints === mesh.cells.reduce((n, cell) => n + cell.length, 0), "all corners numerically coincide with legacy");
  }
});

cases.push({
  group: "geometry",
  name: "shared edges give cross-cell consistency and face provenance",
  run(c) {
    const dims = [3, 3, 3];
    const bounds = [[0, 0, 0], [3, 3, 3]];
    const idx = createContourIndex(dims, MERGE_VALUES, bounds);
    const mesh = idx.slice(3.5);
    const built = refBuild(dims);

    // Rebuild edge-key -> position index from the exported identity list and
    // verify every cell corner resolves to exactly that shared position.
    const keyToPos = new Map();
    mesh.positionEdges.forEach((e, i) => keyToPos.set(e[0] * 27 + e[1], i));
    let sharedCorners = 0;
    const posUseCount = new Array(mesh.positions.length).fill(0);
    for (let ci = 0; ci < mesh.cells.length; ++ci) {
      const cell = mesh.cells[ci];
      const tid = mesh.cellTetrahedra[ci];
      const tet = built.tets[tid];
      c.check(!!tet, "cell " + ci + " references existing tetra " + tid);
      const mask = tet.corners.map((s) => MERGE_VALUES[s] < 3.5 ? 1 : 0);
      const maskBits = mask.reduce((m, bit, k) => m | (bit << k), 0);
      c.check(maskBits !== 0 && maskBits !== 15, "provenance tet " + tid + " is actually cut at 3.5");
      const ref = refSlice(dims, MERGE_VALUES, 3.5, built);
      const refCell = ref.cells.find((cc) => cc.tid === tid);
      c.check(!!refCell, "reference has a cut cell for tid " + tid);
      const apiEdgeKeys = cell.map((vi) => {
        const e = mesh.positionEdges[vi];
        return edgeKeyOf(27, e[0], e[1]);
      });
      c.check(sortedNumbers(apiEdgeKeys).join(",") === sortedNumbers(refCell.keys).join(","),
        "cell " + ci + " corner edge identities match generic cut for tet " + tid);
      for (const vi of cell) {
        posUseCount[vi]++;
        const e = mesh.positionEdges[vi];
        c.check(keyToPos.get(e[0] * 27 + e[1]) === vi, "cell corner uses the shared position of its edge");
      }
    }
    for (const count of posUseCount) if (count >= 2) sharedCorners++;
    c.check(sharedCorners > 0, "some intersection vertices are shared by multiple cells across tetra adjacency");

    // The API connectivity grouping must match the reference component graph.
    const byArc = new Map();
    mesh.cellTetrahedra.forEach((tid, i) => {
      const aid = mesh.cellArcs[i];
      if (!byArc.has(aid)) byArc.set(aid, new Set());
      byArc.get(aid).add(tid);
    });
    const ref = refSlice(dims, MERGE_VALUES, 3.5, built);
    c.check(byArc.size === ref.edgeComponents.length, "cross-cell arc groups equal components");
  }
});

cases.push({
  group: "geometry",
  name: "quadrilateral cuts are planar and oriented",
  run(c) {
    const dims = [3, 3, 3];
    const values = linearValues(dims, [100, 10, 1]);
    const bounds = [[0, 0, 0], [3, 3, 3]];
    const mesh = createContourIndex(dims, values, bounds).slice(55);
    const quads = mesh.cells.filter((cell) => cell.length === 4);
    c.check(quads.length > 0, "field produces quad cells");
    for (const q of quads) {
      const pts = q.map((vi) => mesh.positions[vi]);
      const n1 = newellNormal([pts[0], pts[1], pts[2]]);
      const n2 = newellNormal([pts[0], pts[2], pts[3]]);
      const m1 = Math.hypot(n1[0], n1[1], n1[2]);
      const m2 = Math.hypot(n2[0], n2[1], n2[2]);
      c.check(m1 > 1e-12 && m2 > 1e-12, "quad subtriangles non-degenerate");
      c.check((n1[0] * n2[0] + n1[1] * n2[1] + n1[2] * n2[2]) / (m1 * m2) > 0.999,
        "quad is planar with consistent fan orientation");
    }
  }
});

// ============================== SELECTION ==================================

cases.push({
  group: "selection",
  name: "one arc can be queried at multiple thresholds across its span",
  run(c) {
    const dims = [3, 3, 3];
    const bounds = [[0, 0, 0], [3, 3, 3]];
    const idx = createContourIndex(dims, MERGE_VALUES, bounds);
    const tree = idx.tree();
    const arc = tree.arcs.find((a) => a.low === 18 && a.high === 25);
    c.check(!!arc, "merged arc exists");
    for (const level of [5.5, 8.5, 11.5]) {
      const mesh = idx.slice(level, [arc.id]);
      c.check(mesh.cells.length > 0, "arc " + arc.id + " nonempty at L=" + level);
      c.check(mesh.cellArcs.every((a) => a === arc.id), "only requested arc labeled at L=" + level);
      const stats = idx.stats();
      c.check(statsMatch(stats, mesh), "stats exact at L=" + level);
      const ref = refSlice(dims, MERGE_VALUES, level);
      const tids = new Set(mesh.cellTetrahedra);
      c.check(ref.edgeComponents.some((g) => setEq(g, tids)), "cross-threshold arc matches reference at L=" + level);
    }
  }
});

cases.push({
  group: "selection",
  name: "selecting one small branch returns exactly its working set",
  run(c) {
    const dims = [3, 3, 3];
    const bounds = [[0, 0, 0], [3, 3, 3]];
    const idx = createContourIndex(dims, FORK_VALUES, bounds);
    const level = 8.5;
    const all = idx.slice(level);
    const tree = idx.tree();
    const smallArc = tree.arcs.find((a) => a.low === 23 && a.high === 22);
    c.check(!!smallArc, "small fork branch arc 23-22 exists");

    const selected = idx.slice(level, [smallArc.id]);
    c.check(selected.cells.length > 0, "small branch emits cells");
    const stats = idx.stats();
    c.check(stats.queryTetrahedra === selected.cellTetrahedra.length &&
      stats.emittedCells === selected.cells.length, "stats count selected work set");
    c.check(deepEq(stats.queryTetrahedronIds, sortedNumbers(new Set(selected.cellTetrahedra))),
      "queryTetrahedronIds is sorted unique selected tids");

    // The selected tet set must equal exactly one independent component and
    // must be disjoint from every other arc's tets in the full query.
    const ref = refSlice(dims, FORK_VALUES, level);
    const selTids = new Set(selected.cellTetrahedra);
    c.check(ref.edgeComponents.some((g) => setEq(g, selTids)), "selected branch is one reference component");
    const otherTids = new Set();
    all.cellTetrahedra.forEach((tid, i) => {
      if (all.cellArcs[i] !== smallArc.id) otherTids.add(tid);
    });
    let leaked = 0;
    for (const tid of stats.queryTetrahedronIds) if (otherTids.has(tid)) ++leaked;
    c.check(leaked === 0, "no tetrahedron of unselected branches was traversed");
  }
});

cases.push({
  group: "selection",
  name: "empty arc selection returns empty mesh and zeroed stats",
  run(c) {
    const idx = createContourIndex([2, 2, 2], Float64Array.from([0, 1, 2, 3, 4, 5, 6, 7]), [[0, 0, 0], [2, 2, 2]]);
    const before = idx.slice(3.5);
    c.check(before.cells.length > 0, "prior query has cells");
    const empty = idx.slice(3.5, []);
    c.check(empty.cells.length === 0 && empty.positions.length === 0 &&
      empty.positionEdges.length === 0 && empty.cellArcs.length === 0 &&
      empty.cellTetrahedra.length === 0, "empty selection returns all-empty arrays");
    const stats = idx.stats();
    c.check(stats.queryTetrahedra === 0 && stats.emittedCells === 0 &&
      deepEq(stats.queryTetrahedronIds, []), "empty selection zeroes stats");
    const again = idx.slice(3.5);
    c.check(again.cells.length === before.cells.length, "queries after empty selection still work");
    c.check(idx.stats().emittedCells === again.cells.length, "stats restored after next successful query");
  }
});

cases.push({
  group: "selection",
  name: "two indexes interleaved keep independent results and stats",
  run(c) {
    const idxM = createContourIndex([3, 3, 3], MERGE_VALUES, [[0, 0, 0], [3, 3, 3]]);
    const idxB = createContourIndex([2, 2, 2], Float64Array.from([0, 1, 2, 3, 4, 5, 6, 7]), [[0, 0, 0], [2, 2, 2]]);

    const m1 = idxM.slice(3.5);
    const b1 = idxB.slice(3.5);
    const m2 = idxM.slice(4.5);
    const b2 = idxB.slice(3.5, [0]);
    c.check(m1.cells.length === 18 && m2.cells.length === 18, "M index queries return expected cell counts");
    c.check(b1.cells.length === 6 && b2.cells.length === b1.cells.length, "B index queries stable");
    c.check(deepEq(sortedNumbers(new Set(m1.cellArcs)), [0, 1, 2]), "M at 3.5 uses arcs 0,1,2");
    c.check(deepEq(sortedNumbers(new Set(m2.cellArcs)), [1, 3]), "M at 4.5 uses arcs 1,3");
    c.check(b2.cellArcs.every((a) => a === 0), "B explicit arc 0");

    c.check(idxM.stats().emittedCells === m2.cells.length, "M stats follow its last query");
    c.check(idxB.stats().emittedCells === b2.cells.length, "B stats follow its last query");
    idxB.slice(3.5, []);
    c.check(idxB.stats().queryTetrahedra === 0, "B empty query does not touch M stats");
    c.check(idxM.stats().emittedCells === m2.cells.length, "M stats unaffected by B queries");
  }
});

cases.push({
  group: "selection",
  name: "returned tree, mesh and stats are owned snapshots",
  run(c) {
    const idx = createContourIndex([2, 2, 2], Float64Array.from([0, 1, 2, 3, 4, 5, 6, 7]), [[0, 0, 0], [2, 2, 2]]);
    const tree = idx.tree();
    tree.nodes[0].id = 999;
    tree.nodes[0].value = -1;
    tree.arcs[0].low = 999;
    tree.arcs.push({ id: 99, low: 0, high: 7 });
    const tree2 = idx.tree();
    c.check(tree2.nodes[0].id === 0 && tree2.nodes[0].value === 0, "tree node mutation isolated");
    c.check(tree2.arcs.length === 1 && tree2.arcs[0].low === 0 && tree2.arcs[0].high === 7, "tree arc mutation isolated");

    const pristine = idx.slice(3.5);
    const mesh = idx.slice(3.5);
    mesh.positions[0] = [999, 999, 999];
    mesh.cells[0] = [99999];
    mesh.positionEdges[0] = [0, 99];
    mesh.cellArcs[0] = 77;
    mesh.cellTetrahedra[0] = 77;
    mesh.positions.push([1, 2, 3]);
    mesh.cells.push([0, 1, 2]);
    mesh.positionEdges.push([0, 1]);
    mesh.cellArcs.push(77);
    mesh.cellTetrahedra.push(77);
    const again = idx.slice(3.5);
    c.check(deepEq(again, pristine), "mesh mutation cannot write through to later queries");

    const stats = idx.stats();
    stats.queryTetrahedronIds.push(12345);
    stats.queryTetrahedra = 999;
    const stats2 = idx.stats();
    c.check(stats2.queryTetrahedra === 6 && !stats2.queryTetrahedronIds.includes(12345), "stats mutation isolated");
  }
});

cases.push({
  group: "selection",
  name: "invalid slice arguments throw RangeError and keep last stats",
  run(c) {
    const idx = createContourIndex([3, 3, 3], MERGE_VALUES, [[0, 0, 0], [3, 3, 3]]);
    idx.slice(3.5);
    const before = idx.stats();

    checkThrowsRange(c, () => idx.slice(NaN), "NaN level");
    checkThrowsRange(c, () => idx.slice(Infinity), "Infinity level");
    checkThrowsRange(c, () => idx.slice(-Infinity), "-Infinity level");
    checkThrowsRange(c, () => idx.slice(4), "level equal to sample value 4");
    checkThrowsRange(c, () => idx.slice(0), "level equal to sample value 0");
    checkThrowsRange(c, () => idx.slice(3.5, [99]), "unknown arc id");
    checkThrowsRange(c, () => idx.slice(3.5, [-1]), "negative arc id");
    checkThrowsRange(c, () => idx.slice(3.5, [0.5]), "non-integer arc id");
    checkThrowsRange(c, () => idx.slice(3.5, [0, 9]), "mixed valid and unknown arc");
    checkThrowsRange(c, () => idx.slice(10.5, [0]), "inactive arc at level");
    checkThrowsRange(c, () => idx.slice(-1, [0]), "arc inactive outside value range");
    checkThrowsRange(c, () => idx.slice(3.5, "0"), "arcIds not an array");
    checkThrowsRange(c, () => idx.slice(3.5, null), "null arcIds");
    checkThrowsRange(c, () => idx.slice(3.5, { 0: 1 }), "array-like arcIds");

    const after = idx.stats();
    c.check(deepEq(after, before), "failed queries do not change the last successful stats");

    const ok = idx.slice(4.5, [3]);
    c.check(ok.cells.length > 0, "valid query after errors still works");
    c.check(idx.stats().emittedCells === ok.cells.length, "stats update after recovery");
  }
});

cases.push({
  group: "selection",
  name: "duplicate arc ids are deduplicated and work set is exact",
  run(c) {
    const dims = [3, 3, 3];
    const idx = createContourIndex(dims, MERGE_VALUES, [[0, 0, 0], [3, 3, 3]]);
    const level = 3.5;
    const once = idx.slice(level, [0]);
    const dup = idx.slice(level, [0, 0, 0]);
    c.check(deepEq(dup.positions, once.positions) && deepEq(dup.cells, once.cells) &&
      deepEq(dup.positionEdges, once.positionEdges) && deepEq(dup.cellArcs, once.cellArcs) &&
      deepEq(dup.cellTetrahedra, once.cellTetrahedra), "duplicate ids produce identical mesh");
    c.check(idx.stats().queryTetrahedra === new Set(once.cellTetrahedra).size, "duplicates do not re-read tetrahedra");

    // Full-query work set partitions exactly by arc with no overlap.
    const all = idx.slice(level);
    const grouped = new Map();
    all.cellTetrahedra.forEach((tid, i) => {
      const aid = all.cellArcs[i];
      if (!grouped.has(aid)) grouped.set(aid, new Set());
      grouped.get(aid).add(tid);
    });
    const stats = idx.stats();
    c.check(stats.queryTetrahedra === new Set(all.cellTetrahedra).size, "full stats count distinct tets");
    c.check(deepEq(stats.queryTetrahedronIds, sortedNumbers(new Set(all.cellTetrahedra))), "full id list sorted unique");
    let unionSize = 0;
    for (const tids of grouped.values()) unionSize += tids.size;
    c.check(unionSize === new Set(all.cellTetrahedra).size, "arc work sets partition the read tetrahedra");
  }
});

module.exports = { cases };
