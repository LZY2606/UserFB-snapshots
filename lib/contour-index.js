'use strict';

/**
 * Contour-tree index over the piecewise-linear field defined on the existing
 * six-tetrahedron marching-tetrahedra complex (see `./tetra-topology.js`).
 *
 * Construction (once):
 *   1. validate and copy dims / values / bounds;
 *   2. build the tetrahedral complex and its 1-skeleton;
 *   3. build the join tree (ascending sublevel sweep, union-find) and the
 *      split tree (descending superlevel sweep);
 *   4. synthesize the augmented contour tree by leaf peeling of the two merge
 *      trees (Carr-Snoeyink-Axen style combine);
 *   5. suppress ordinary degree-2 sample nodes and number the returned arcs
 *      by (low value, high value);
 *   6. attribute every tetrahedron's cut intervals to contour arcs and build
 *      the per-arc threshold enumeration index.
 *
 * Queries (`slice`) only touch the tetrahedra indexed by the requested arcs at
 * the requested level; intersection vertices are shared by canonical global
 * tetra-edge identity (never by floating-point position welding).
 */

var topology = require("./tetra-topology.js");
var TETRA_CUT_FACES = topology.TETRA_CUT_FACES;

function RangeError_(message) {
  return new RangeError(message);
}

function isFiniteNumber(x) {
  return typeof x === "number" && Number.isFinite(x);
}

// ---------------------------------------------------------------------------
// Argument validation and defensive copies
// ---------------------------------------------------------------------------

function validateDims(dims) {
  if (!dims || typeof dims.length !== "number" || dims.length !== 3) {
    throw RangeError_("dims must be a 3-vector [nx, ny, nz]");
  }
  var out = [dims[0], dims[1], dims[2]];
  for (var i = 0; i < 3; ++i) {
    if (!Number.isInteger(out[i]) || out[i] < 2) {
      throw RangeError_("dims each axis must be an integer >= 2");
    }
  }
  return out;
}

function copyValues(values, sampleCount) {
  if (values == null) {
    throw RangeError_("values is required");
  }
  var copied;
  if (typeof values.length === "number") {
    copied = Float64Array.from(values);
  } else {
    throw RangeError_("values must be an array or Float64Array");
  }
  if (copied.length !== sampleCount) {
    throw RangeError_("values length must equal nx*ny*nz (" + sampleCount + ")");
  }
  for (var i = 0; i < sampleCount; ++i) {
    var v = copied[i];
    if (!Number.isFinite(v)) {
      throw RangeError_("values must all be finite");
    }
    if (Math.abs(v) > 1e6) {
      throw RangeError_("values absolute magnitude must not exceed 1e6");
    }
  }
  var sorted = Float64Array.from(copied);
  sorted.sort();
  for (var j = 1; j < sampleCount; ++j) {
    var gap = sorted[j] - sorted[j - 1];
    // Tiny tolerance only for floating-point rounding at the 1e-4 boundary.
    if (!(gap >= 1e-4 - 1e-12)) {
      throw RangeError_("values must be pairwise distinct with minimum gap >= 1e-4");
    }
  }
  return copied;
}

function validateBounds(bounds, dims) {
  if (bounds === undefined || bounds === null) {
    return [[0, 0, 0], [dims[0], dims[1], dims[2]]];
  }
  if (typeof bounds.length !== "number" || bounds.length !== 2) {
    throw RangeError_("bounds must be [[lo0,lo1,lo2],[hi0,hi1,hi2]]");
  }
  var lo = bounds[0];
  var hi = bounds[1];
  if (!lo || !hi || typeof lo.length !== "number" || lo.length !== 3 ||
      typeof hi.length !== "number" || hi.length !== 3) {
    throw RangeError_("bounds must contain two 3-vectors");
  }
  var outLo = [lo[0], lo[1], lo[2]];
  var outHi = [hi[0], hi[1], hi[2]];
  for (var i = 0; i < 3; ++i) {
    if (!isFiniteNumber(outLo[i]) || !isFiniteNumber(outHi[i])) {
      throw RangeError_("bounds components must be finite");
    }
    if (!(outLo[i] < outHi[i])) {
      throw RangeError_("bounds must be strictly increasing on every axis");
    }
  }
  return [outLo, outHi];
}

// ---------------------------------------------------------------------------
// Complex topology
// ---------------------------------------------------------------------------

function buildComplex(dims) {
  var sampleCount = dims[0] * dims[1] * dims[2];
  var tets = new Array(topology.tetrahedronCount(dims));
  var adjSets = new Array(sampleCount);
  for (var i = 0; i < sampleCount; ++i) {
    adjSets[i] = new Set();
  }
  topology.forEachTetra(dims, function (tid, info) {
    tets[tid] = { tid: tid, corners: info.corners };
    var c = info.corners;
    for (var a = 0; a < 4; ++a) {
      for (var b = a + 1; b < 4; ++b) {
        adjSets[c[a]].add(c[b]);
        adjSets[c[b]].add(c[a]);
      }
    }
  });
  var adj = new Array(sampleCount);
  for (var s = 0; s < sampleCount; ++s) {
    adj[s] = Array.from(adjSets[s]);
  }
  return { sampleCount: sampleCount, tets: tets, adj: adj };
}

// ---------------------------------------------------------------------------
// Join / split merge trees via union-find sweeps over the tetra 1-skeleton
// ---------------------------------------------------------------------------

function buildMergeDirected(sampleCount, adj, values, descending) {
  var order = new Array(sampleCount);
  for (var i = 0; i < sampleCount; ++i) {
    order[i] = i;
  }
  order.sort(function (a, b) {
    return descending ? values[b] - values[a] : values[a] - values[b];
  });

  var dsu = new Int32Array(sampleCount);
  var rep = new Int32Array(sampleCount);
  for (var v0 = 0; v0 < sampleCount; ++v0) {
    dsu[v0] = v0;
    rep[v0] = v0;
  }
  var active = new Uint8Array(sampleCount);

  function find(x) {
    while (dsu[x] !== x) {
      dsu[x] = dsu[dsu[x]];
      x = dsu[x];
    }
    return x;
  }

  // Directed low-value -> high-value adjacency of the merge tree (all samples
  // are nodes; ordinary vertices remain as degree-2 chain nodes).
  var next = new Array(sampleCount);
  var prev = new Array(sampleCount);
  for (var k = 0; k < sampleCount; ++k) {
    next[k] = [];
    prev[k] = [];
  }

  for (var oi = 0; oi < order.length; ++oi) {
    var v = order[oi];
    active[v] = 1;
    dsu[v] = v;
    rep[v] = v;

    var roots = new Set();
    var neighbors = adj[v];
    for (var ni = 0; ni < neighbors.length; ++ni) {
      var u = neighbors[ni];
      if (active[u]) {
        roots.add(find(u));
      }
    }
    roots.forEach(function (root) {
      var rc = rep[root];
      var lo = values[rc] < values[v] ? rc : v;
      var hi = lo === rc ? v : rc;
      next[lo].push(hi);
      prev[hi].push(lo);
      dsu[find(root)] = v;
    });
    rep[find(v)] = v;
  }

  return { next: next, prev: prev };
}

// ---------------------------------------------------------------------------
// Synthesize the augmented contour tree by interleaved leaf peeling of the
// join tree (J) and split tree (S).  Port of the canonical combine used in
// Carr-Snoeyink-Axen contour-tree implementations; the fuzz reference suite
// verifies that every rule level's components match the resulting arcs.
// ---------------------------------------------------------------------------

function removeWorkingNode(xi, next, prev) {
  var nn = next[xi];
  var pp = prev[xi];
  if (pp.length === 1 && nn.length === 1) {
    var p = pp[0];
    var n = nn[0];
    var pNext = next[p];
    var pi = pNext.indexOf(xi);
    if (pi >= 0) {
      pNext[pi] = n;
    }
    var nPrev = prev[n];
    var nj = nPrev.indexOf(xi);
    if (nj >= 0) {
      nPrev[nj] = p;
    }
  } else if (pp.length === 0 && nn.length === 1) {
    var n1 = nn[0];
    var arr1 = prev[n1];
    var i1 = arr1.indexOf(xi);
    if (i1 >= 0) {
      arr1.splice(i1, 1);
    }
  } else if (pp.length === 1 && nn.length === 0) {
    var p1 = pp[0];
    var arr2 = next[p1];
    var i2 = arr2.indexOf(xi);
    if (i2 >= 0) {
      arr2.splice(i2, 1);
    }
  }
  // Isolated node: nothing to remove.
}

function synthesizeContourTree(sampleCount, join, split) {
  var jNext = join.next.map(function (a) { return a.slice(); });
  var jPrev = join.prev.map(function (a) { return a.slice(); });
  var sNext = split.next.map(function (a) { return a.slice(); });
  var sPrev = split.prev.map(function (a) { return a.slice(); });

  var ctNext = new Array(sampleCount);
  for (var i = 0; i < sampleCount; ++i) {
    ctNext[i] = [];
  }

  function addArc(fr, to) {
    ctNext[fr].push(to);
  }

  var queue = [];
  for (var v = 0; v < sampleCount; ++v) {
    if (sNext[v].length + jPrev[v].length === 1) {
      queue.push(v);
    }
  }

  var processed = new Uint8Array(sampleCount);
  var guard = 0;
  var maxSteps = sampleCount * sampleCount + 16;

  while (queue.length > 0) {
    var xi = queue.shift();
    if (processed[xi]) {
      continue;
    }
    if (++guard > maxSteps) {
      throw new Error("contour tree synthesis did not terminate");
    }

    var snN = sNext[xi];
    var snP = sPrev[xi];
    var jnN = jNext[xi];
    var jpP = jPrev[xi];

    if (snN.length === 0 && snP.length === 0 && jnN.length === 0 && jpP.length === 0) {
      processed[xi] = 1;
      continue;
    }

    var xj;
    var fr;
    var to;
    if (snN.length === 0) {
      // Maximum-type leaf of the split tree: its surviving split predecessor
      // is the lower endpoint of the emitted contour arc.
      if (snP.length !== 1) {
        throw new Error("contour tree synthesis: unexpected split leaf degree at " + xi);
      }
      xj = snP[0];
      removeWorkingNode(xi, jNext, jPrev);
      removeWorkingNode(xi, sNext, sPrev);
      fr = xj;
      to = xi;
    } else {
      // Minimum-type leaf (or contracted frontier): the unique join successor
      // is the higher endpoint of the emitted contour arc.
      if (jnN.length !== 1) {
        throw new Error("contour tree synthesis: unexpected join leaf degree at " + xi);
      }
      xj = jnN[0];
      removeWorkingNode(xi, jNext, jPrev);
      removeWorkingNode(xi, sNext, sPrev);
      fr = xi;
      to = xj;
    }

    addArc(fr, to);
    processed[xi] = 1;

    if (!processed[xj] && sNext[xj].length + jPrev[xj].length === 1) {
      queue.push(xj);
    }
  }

  return ctNext;
}

// ---------------------------------------------------------------------------
// Suppress degree-2 nodes, number arcs, and map augmented edges to public arcs
// ---------------------------------------------------------------------------

function buildPublicTree(dims, values, ctNext) {
  var n = values.length;
  var und = new Array(n);
  for (var i = 0; i < n; ++i) {
    und[i] = [];
  }
  for (var lo = 0; lo < n; ++lo) {
    var outs = ctNext[lo];
    for (var oi = 0; oi < outs.length; ++oi) {
      var hi = outs[oi];
      und[lo].push(hi);
      und[hi].push(lo);
    }
  }

  var critical = [];
  for (var v = 0; v < n; ++v) {
    if (und[v].length !== 2) {
      critical.push(v);
    }
  }

  var seenPairs = new Set();
  var augEdgeArc = new Map();

  // Trace every compressed chain from each critical endpoint; collect pairs
  // and the augmented edge keys belonging to each chain.
  var chains = [];
  for (var ci = 0; ci < critical.length; ++ci) {
    var c = critical[ci];
    var starts = und[c];
    for (var si = 0; si < starts.length; ++si) {
      var prev = c;
      var cur = starts[si];
      var chain = [c, cur];
      while (und[cur].length === 2) {
        var nbs = und[cur];
        var nextNode = nbs[0] === prev ? nbs[1] : nbs[0];
        prev = cur;
        cur = nextNode;
        chain.push(cur);
      }
      var endpoint = cur;
      var pairKey = topology.edgeKey(n, c, endpoint);
      if (seenPairs.has(pairKey)) {
        continue;
      }
      seenPairs.add(pairKey);
      var loNode = values[c] < values[endpoint] ? c : endpoint;
      var hiNode = loNode === c ? endpoint : c;
      chains.push({ low: loNode, high: hiNode, chain: chain });
    }
  }

  chains.sort(function (a, b) {
    return values[a.low] - values[b.low] || values[a.high] - values[b.high] ||
      a.low - b.low || a.high - b.high;
  });

  var arcs = chains.map(function (ch, id) {
    for (var e = 0; e < ch.chain.length - 1; ++e) {
      var key = topology.edgeKey(n, ch.chain[e], ch.chain[e + 1]);
      augEdgeArc.set(key, id);
    }
    return { id: id, low: ch.low, high: ch.high };
  });

  var nodes = critical.slice().sort(function (a, b) {
    return values[a] - values[b];
  }).map(function (id) {
    // `id` is the original sample-point index, which is also the grid vertex
    // identity carried by the node (`vertex`).
    return { id: id, vertex: id, value: values[id] };
  });

  return { nodes: nodes, arcs: arcs, und: und, augEdgeArc: augEdgeArc };
}

// ---------------------------------------------------------------------------
// Build the arc -> tetrahedron cut-interval index
// ---------------------------------------------------------------------------

function buildArcTetraIndex(dims, values, complex, publicTree) {
  var n = values.length;
  var arcs = publicTree.arcs;
  var augEdgeArc = publicTree.augEdgeArc;
  var und = publicTree.und;
  var arcOccurrences = arcs.map(function () { return []; });

  // Root the augmented tree once so edge-path queries are O(path length)
  // climbs instead of a full BFS per tetrahedron segment.
  var root = 0;
  for (var ri = 1; ri < n; ++ri) {
    if (values[ri] < values[root]) root = ri;
  }
  var rootParent = new Int32Array(n);
  var depth = new Int32Array(n);
  for (var rp0 = 0; rp0 < n; ++rp0) rootParent[rp0] = -2;
  rootParent[root] = root;
  (function rootTree() {
    var queue = [root];
    var head = 0;
    while (head < queue.length) {
      var x = queue[head++];
      var nbs = und[x];
      for (var k = 0; k < nbs.length; ++k) {
        var y = nbs[k];
        if (rootParent[y] === -2) {
          rootParent[y] = x;
          depth[y] = depth[x] + 1;
          queue.push(y);
        }
      }
    }
  })();

  // Path between two augmented-tree nodes.  The Reeb image of a tetra edge is
  // the unique monotone contour-tree path between its sample endpoints.
  function treePath(u, v) {
    var a = u;
    var b = v;
    while (depth[a] > depth[b]) a = rootParent[a];
    while (depth[b] > depth[a]) b = rootParent[b];
    while (a !== b) {
      a = rootParent[a];
      b = rootParent[b];
    }
    var lca = a;
    var path = [];
    var x = u;
    while (true) {
      path.push(x);
      if (x === lca) break;
      x = rootParent[x];
    }
    var tail = [];
    x = v;
    while (x !== lca) {
      tail.push(x);
      x = rootParent[x];
    }
    for (var i = tail.length - 1; i >= 0; --i) path.push(tail[i]);
    return path;
  }

  for (var ti = 0; ti < complex.tets.length; ++ti) {
    var tet = complex.tets[ti];
    var corners = tet.corners;

    // A tetra's cut mask only changes when the level crosses one of its four
    // corner values, so there are at most three stable mask intervals.
    var localOrder = [0, 1, 2, 3].sort(function (a, b) {
      return values[corners[a]] - values[corners[b]];
    });

    for (var seg = 0; seg < 3; ++seg) {
      var b0 = values[corners[localOrder[seg]]];
      var b1 = values[corners[localOrder[seg + 1]]];
      if (!(b0 < b1)) {
        continue; // globally distinct values make this unreachable
      }

      // For levels in (b0,b1) the seg+1 lowest corners are below the level.
      var mask = 0;
      for (var k = 0; k <= seg; ++k) {
        mask |= 1 << localOrder[k];
      }
      var face = TETRA_CUT_FACES[mask];
      if (!face) {
        continue;
      }

      // The first cut record is a crossing edge valid throughout the segment;
      // resolve the contour arcs its CT path traverses and intersect each
      // arc's value run with this mask interval.
      var record = face[0];
      var path = treePath(corners[record[0]], corners[record[1]]);
      if (path.length < 2) {
        throw new Error("contour index: failed to resolve tetra edge path");
      }

      var runArc = -1;
      var runLo = Infinity;
      var runHi = -Infinity;
      function flushRun() {
        if (runArc < 0) {
          return;
        }
        var ol = b0 > runLo ? b0 : runLo;
        var oh = b1 < runHi ? b1 : runHi;
        if (ol < oh) {
          arcOccurrences[runArc].push({ tid: tet.tid, lo: ol, hi: oh });
        }
        runArc = -1;
        runLo = Infinity;
        runHi = -Infinity;
      }

      for (var pe = 0; pe < path.length - 1; ++pe) {
        var pa = path[pe];
        var pb = path[pe + 1];
        var aid = augEdgeArc.get(topology.edgeKey(n, pa, pb));
        var va = values[pa];
        var vb = values[pb];
        var eLo = va < vb ? va : vb;
        var eHi = va < vb ? vb : va;
        if (aid === undefined) {
          flushRun();
          continue;
        }
        if (aid !== runArc) {
          flushRun();
          runArc = aid;
          runLo = eLo;
          runHi = eHi;
        } else {
          if (eLo < runLo) runLo = eLo;
          if (eHi > runHi) runHi = eHi;
        }
      }
      flushRun();
    }
  }

  return arcOccurrences;
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

function createContourIndex(dimsInput, valuesInput, boundsInput) {
  var dims = validateDims(dimsInput);
  var sampleCount = dims[0] * dims[1] * dims[2];
  var values = copyValues(valuesInput, sampleCount);
  var bounds = validateBounds(boundsInput, dims);

  var valueSet = new Set(values);
  var complex = buildComplex(dims);

  var joinTree = buildMergeDirected(sampleCount, complex.adj, values, false);
  var splitTree = buildMergeDirected(sampleCount, complex.adj, values, true);
  var ctNext = synthesizeContourTree(sampleCount, joinTree, splitTree);
  var publicTree = buildPublicTree(dims, values, ctNext);
  var arcOccurrences = buildArcTetraIndex(dims, values, complex, publicTree);

  var tetrahedronCount = complex.tets.length;
  var lastStats = {
    sampleCount: sampleCount,
    tetrahedronCount: tetrahedronCount,
    queryTetrahedra: 0,
    emittedCells: 0,
    queryTetrahedronIds: []
  };

  function activeArcIds(level) {
    var ids = [];
    var arcs = publicTree.arcs;
    for (var i = 0; i < arcs.length; ++i) {
      var arc = arcs[i];
      if (values[arc.low] < level && level < values[arc.high]) {
        ids.push(arc.id);
      }
    }
    return ids;
  }

  function snapshotTree() {
    return {
      nodes: publicTree.nodes.map(function (node) {
        return { id: node.id, vertex: node.vertex, value: node.value };
      }),
      arcs: publicTree.arcs.map(function (arc) {
        return { id: arc.id, low: arc.low, high: arc.high };
      })
    };
  }

  function snapshotStats() {
    return {
      sampleCount: lastStats.sampleCount,
      tetrahedronCount: lastStats.tetrahedronCount,
      queryTetrahedra: lastStats.queryTetrahedra,
      emittedCells: lastStats.emittedCells,
      queryTetrahedronIds: lastStats.queryTetrahedronIds.slice()
    };
  }

  function slice(level, arcIds) {
    // ---- Validate every argument before touching the last successful stats.
    if (!isFiniteNumber(level)) {
      throw RangeError_("slice level must be a finite number");
    }
    if (valueSet.has(level)) {
      throw RangeError_("slice level must not equal any sampled value");
    }

    var selectedIds;
    if (arcIds === undefined) {
      selectedIds = activeArcIds(level);
    } else {
      if (!Array.isArray(arcIds)) {
        throw RangeError_("arcIds must be an array of arc ids");
      }
      var dedup = new Set();
      for (var ai = 0; ai < arcIds.length; ++ai) {
        var id = arcIds[ai];
        if (!Number.isInteger(id) || id < 0 || id >= publicTree.arcs.length) {
          throw RangeError_("unknown arc id: " + id);
        }
        dedup.add(id);
      }
      selectedIds = Array.from(dedup);
      for (var si = 0; si < selectedIds.length; ++si) {
        var arc = publicTree.arcs[selectedIds[si]];
        if (!(values[arc.low] < level && level < values[arc.high])) {
          throw RangeError_("arc " + arc.id + " is not active at level " + level);
        }
      }
    }

    // ---- Enumerate exactly the indexed tetrahedra covering this level.
    var readByTet = new Map(); // tid -> arc id
    for (var sel = 0; sel < selectedIds.length; ++sel) {
      var aid = selectedIds[sel];
      var occurrences = arcOccurrences[aid];
      for (var oi = 0; oi < occurrences.length; ++oi) {
        var occ = occurrences[oi];
        if (occ.lo < level && level < occ.hi) {
          if (!readByTet.has(occ.tid)) {
            readByTet.set(occ.tid, aid);
          }
        }
      }
    }

    var tetraIds = Array.from(readByTet.keys()).sort(function (a, b) { return a - b; });

    // ---- Cut the enumerated tetrahedra with the shared primitive table and
    //      share one position per canonical global tetra edge.
    var positions = [];
    var positionEdges = [];
    var positionByEdge = new Map();
    var cells = [];
    var cellArcs = [];
    var cellTetrahedra = [];

    function positionForEdge(u, v) {
      var key = topology.edgeKey(sampleCount, u, v);
      var existing = positionByEdge.get(key);
      if (existing !== undefined) {
        return existing;
      }
      var canonicalU = u < v ? u : v;
      var canonicalV = u < v ? v : u;
      var position = topology.edgeRootPosition(dims, bounds, values, canonicalU, canonicalV, level);
      var index = positions.length;
      positions.push(position);
      positionEdges.push([canonicalU, canonicalV]);
      positionByEdge.set(key, index);
      return index;
    }

    for (var ti = 0; ti < tetraIds.length; ++ti) {
      var tid = tetraIds[ti];
      var tet = complex.tets[tid];
      var corners = tet.corners;
      var mask = 0;
      for (var k = 0; k < 4; ++k) {
        if (values[corners[k]] < level) {
          mask |= 1 << k;
        }
      }
      var face = TETRA_CUT_FACES[mask];
      if (!face) {
        // The segment index only lists cut intervals; this is a defensive
        // guard that keeps the emitted cell count aligned with the work set.
        continue;
      }
      var arcId = readByTet.get(tid);
      var cell = new Array(face.length);
      for (var fi = 0; fi < face.length; ++fi) {
        var record = face[fi];
        cell[fi] = positionForEdge(corners[record[0]], corners[record[1]]);
      }
      cells.push(cell);
      cellArcs.push(arcId);
      cellTetrahedra.push(tid);
    }

    // ---- Commit statistics only after a successful query.  All returned
    //      arrays are freshly built owned snapshots.
    lastStats = {
      sampleCount: sampleCount,
      tetrahedronCount: tetrahedronCount,
      queryTetrahedra: tetraIds.length,
      emittedCells: cells.length,
      queryTetrahedronIds: tetraIds.slice()
    };

    return {
      positions: positions,
      cells: cells,
      positionEdges: positionEdges,
      cellArcs: cellArcs,
      cellTetrahedra: cellTetrahedra
    };
  }

  return {
    tree: snapshotTree,
    slice: slice,
    stats: snapshotStats
  };
}

module.exports = {
  createContourIndex: createContourIndex
};
