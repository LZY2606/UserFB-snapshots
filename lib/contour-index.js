/**
 * Contour index: build once, query repeatedly.
 *
 * The field is the piecewise-linear interpolation of `values` on the
 * six-tetrahedron-per-cube complex shared with the legacy marching
 * tetrahedra entry (see ./tetrahedra.js).  Nothing here switches the
 * representation to trilinear fields, Surface Nets or an edge graph
 * approximation.
 *
 * Construction
 * ------------
 * 1. The input is copied into a Float64Array; the tetrahedral complex is
 *    enumerated once, assigning every tetrahedron the global id
 *    `cubeId * 6 + tetraListIndex` with cube cells numbered x-fastest.
 * 2. Rule levels are the midpoints between consecutive distinct sample
 *    values.  At each rule level the crossing tetrahedra are grouped into
 *    contour components with a typed-array union-find over shared cut
 *    tetrahedron faces (the independent face-adjacency connectivity); the
 *    query path itself still shares intersection points by the global
 *    tetra-edge identity (the two ascending sample indices).
 * 3. Sweeping the rule levels in value order and matching component
 *    lineages by their shared tetrahedra across the single sample event
 *    between adjacent levels synthesizes the augmented contour tree:
 *    ordinary degree-two chains are contracted, leaving exactly the
 *    birth / death / merge / split nodes (the same critical set obtained
 *    from the ascending join tree and descending split tree union-find
 *    sweeps over the tetra-edge graph).  Every contracted arc remembers
 *    the tetrahedra whose cut patches ever belonged to its lineage.
 *
 * A `slice(level, arcIds)` query enumerates only the remembered
 * tetrahedra of the selected active arcs, shares intersection points by
 * global edge key (never by floating position), and returns owned
 * snapshot arrays plus the exact working set read for stats().
 */
"use strict";

var tetra = require("./tetrahedra.js");
var CUT_CASES = tetra.TETRA_CUT_CASES;

function createContourIndex(dims, values, bounds) {
  // ------------------------------------------------------------------
  // Input validation and defensive copies
  // ------------------------------------------------------------------
  if (!Array.isArray(dims) || dims.length !== 3) {
    throw new RangeError("createContourIndex: dims must be a 3-element array");
  }
  var nx = dims[0], ny = dims[1], nz = dims[2];
  if (!Number.isInteger(nx) || !Number.isInteger(ny) || !Number.isInteger(nz) ||
      nx < 2 || ny < 2 || nz < 2) {
    throw new RangeError("createContourIndex: every dims axis must be an integer >= 2");
  }
  var sampleCount = nx * ny * nz;

  if (values === null || typeof values !== "object" ||
      typeof values.length !== "number") {
    throw new RangeError("createContourIndex: values must be an array or Float64Array");
  }
  if (values.length !== sampleCount) {
    throw new RangeError("createContourIndex: values.length (" + values.length +
      ") must equal dims[0]*dims[1]*dims[2] (" + sampleCount + ")");
  }

  var V = new Float64Array(sampleCount);
  var valueSet = new Set();
  for (var i = 0; i < sampleCount; ++i) {
    var v = values[i];
    if (typeof v !== "number" || !Number.isFinite(v)) {
      throw new RangeError("createContourIndex: every value must be a finite number");
    }
    if (Math.abs(v) > 1e6) {
      throw new RangeError("createContourIndex: every value must have |value| <= 1e6");
    }
    V[i] = v;
    valueSet.add(v);
  }

  // Pairwise distinctness and the minimum-gap contract, checked through
  // the sorted order (the minimum pairwise gap is an adjacent gap).
  var order = new Array(sampleCount);
  for (i = 0; i < sampleCount; ++i) order[i] = i;
  order.sort(function (a, b) { return V[a] - V[b] || a - b; });
  for (var r = 1; r < sampleCount; ++r) {
    var gap = V[order[r]] - V[order[r - 1]];
    if (!(gap > 0)) {
      throw new RangeError("createContourIndex: values must be pairwise distinct");
    }
    if (gap < 1e-4) {
      throw new RangeError("createContourIndex: minimum difference between values must be >= 1e-4");
    }
  }

  if (bounds === undefined || bounds === null) {
    bounds = [[0, 0, 0], [nx, ny, nz]];
  }
  if (!Array.isArray(bounds) || bounds.length !== 2 ||
      !Array.isArray(bounds[0]) || !Array.isArray(bounds[1]) ||
      bounds[0].length !== 3 || bounds[1].length !== 3) {
    throw new RangeError("createContourIndex: bounds must be [[lo0,lo1,lo2],[hi0,hi1,hi2]]");
  }
  var B = [
    [Number(bounds[0][0]), Number(bounds[0][1]), Number(bounds[0][2])],
    [Number(bounds[1][0]), Number(bounds[1][1]), Number(bounds[1][2])]
  ];
  for (var ax = 0; ax < 3; ++ax) {
    if (!Number.isFinite(B[0][ax]) || !Number.isFinite(B[1][ax])) {
      throw new RangeError("createContourIndex: bounds must be finite");
    }
    if (!(B[0][ax] < B[1][ax])) {
      throw new RangeError("createContourIndex: bounds must be strictly increasing on every axis");
    }
  }

  // Physical position of every sample, using the legacy mapping
  // lo + (hi - lo) * latticeCoordinate / dims.
  var coords = new Float64Array(sampleCount * 3);
  for (var s = 0; s < sampleCount; ++s) {
    var x = s % nx;
    var y = Math.floor(s / nx) % ny;
    var z = Math.floor(s / (nx * ny));
    coords[s * 3]     = B[0][0] + (B[1][0] - B[0][0]) * x / nx;
    coords[s * 3 + 1] = B[0][1] + (B[1][1] - B[0][1]) * y / ny;
    coords[s * 3 + 2] = B[0][2] + (B[1][2] - B[0][2]) * z / nz;
  }

  // ------------------------------------------------------------------
  // Enumerate the six-tetrahedron complex (construction-time only).
  // ------------------------------------------------------------------
  var cellCount = (nx - 1) * (ny - 1) * (nz - 1);
  var tetrahedronCount = cellCount * 6;
  var tetSamples = new Array(tetrahedronCount);
  for (var tid = 0; tid < tetrahedronCount; ++tid) {
    tetSamples[tid] = tetra.tetraSampleIds(tid, dims);
  }

  // The four triangular faces of a tetra, as slot triples.  Precompute the
  // neighbouring tetra across each face (-1 on the domain boundary) so the
  // per-rule-level connectivity sweep is a simple typed-array DSU.
  var FACE_SLOTS = [[0, 1, 2], [0, 1, 3], [0, 2, 3], [1, 2, 3]];
  var faceNeighbor = new Array(tetrahedronCount);
  (function buildFaceNeighbors() {
    var faceOwners = new Map();
    var faceKeyOf = function (ids) {
      return [ids[0], ids[1], ids[2]].sort(function (a, b) { return a - b; }).join(",");
    };
    for (var t = 0; t < tetrahedronCount; ++t) {
      var q = tetSamples[t];
      faceNeighbor[t] = [-1, -1, -1, -1];
      for (var f = 0; f < 4; ++f) {
        var sl = FACE_SLOTS[f];
        var key = faceKeyOf([q[sl[0]], q[sl[1]], q[sl[2]]]);
        var owners = faceOwners.get(key);
        if (!owners) { owners = []; faceOwners.set(key, owners); }
        owners.push([t, f]);
      }
    }
    faceOwners.forEach(function (owners) {
      if (owners.length === 2) {
        var a = owners[0], b = owners[1];
        faceNeighbor[a[0]][a[1]] = b[0];
        faceNeighbor[b[0]][b[1]] = a[0];
      }
    });
  })();

  // Rule-level slice components: crossing tetrahedra are joined through
  // shared cut faces (the independent face-adjacency connectivity graph).
  // Returns { comps: tet-id arrays, compOfTet: Int32Array(-1 outside) }.
  function faceComponents(level) {
    var parent = new Int32Array(tetrahedronCount);
    for (var i = 0; i < tetrahedronCount; ++i) parent[i] = i;
    function find(x) {
      while (parent[x] !== x) { parent[x] = parent[parent[x]]; x = parent[x]; }
      return x;
    }
    function union(a, b) {
      var ra = find(a), rb = find(b);
      if (ra !== rb) parent[rb] = ra;
    }

    var crossing = new Uint8Array(tetrahedronCount);
    var crossList = [];
    for (var t = 0; t < tetrahedronCount; ++t) {
      var q = tetSamples[t];
      var mask = tetra.tetraMask(V, q, level);
      if (mask !== 0 && mask !== 15) { crossing[t] = 1; crossList.push(t); }
    }

    for (var ci = 0; ci < crossList.length; ++ci) {
      var tId = crossList[ci];
      var qq = tetSamples[tId];
      for (var f = 0; f < 4; ++f) {
        var nb = faceNeighbor[tId][f];
        if (nb < 0 || !crossing[nb]) continue;
        var sl = FACE_SLOTS[f];
        var below = 0;
        if (V[qq[sl[0]]] < level) ++below;
        if (V[qq[sl[1]]] < level) ++below;
        if (V[qq[sl[2]]] < level) ++below;
        if (below === 0 || below === 3) continue; // this face is not cut
        union(tId, nb);
      }
    }

    var rootToComp = new Map();
    var comps = [];
    var compOfTet = new Int32Array(tetrahedronCount);
    compOfTet.fill(-1);
    for (var k = 0; k < crossList.length; ++k) {
      var tid = crossList[k];
      var root = find(tid);
      var cid = rootToComp.get(root);
      if (cid === undefined) { cid = comps.length; rootToComp.set(root, cid); comps.push([]); }
      comps[cid].push(tid);
      compOfTet[tid] = cid;
    }
    return { comps: comps, compOfTet: compOfTet };
  }

  // ------------------------------------------------------------------
  // Lineage sweep over the N-1 inter-sample rule intervals.
  // ------------------------------------------------------------------
  var sorted = order; // ascending by value (ties broken by id, but values
                       // are pairwise distinct so the tie break is inert)
  var sortedValues = new Float64Array(sampleCount);
  for (i = 0; i < sampleCount; ++i) sortedValues[i] = V[sorted[i]];

  function gapLevel(g) {
    return (sortedValues[g] + sortedValues[g + 1]) * 0.5;
  }

  // Lifecycle arcs: a chain of one-to-one component continuations between
  // critical events.  `hi === -1` while still open.
  var lifecycle = [];
  var firstGap = faceComponents(gapLevel(0));
  var previousAssign = firstGap.comps.map(function (compTets) {
    lifecycle.push({ lo: sorted[0], hi: -1, tets: new Set(compTets) });
    return lifecycle.length - 1;
  });
  var previous = firstGap.comps;

  function unionFind(n) {
    var p = new Array(n);
    for (var qq = 0; qq < n; ++qq) p[qq] = qq;
    return {
      find: function (x) { while (p[x] !== x) { p[x] = p[p[x]]; x = p[x]; } return x; },
      union: function (a, b) {
        var ra = this.find(a), rb = this.find(b);
        if (ra !== rb) p[rb] = ra;
      }
    };
  }

  var gapCount = sampleCount - 1;
  for (var g = 0; g < gapCount - 1; ++g) {
    var eventNode = sorted[g + 1]; // sample whose value is crossed here
    var below = previous;
    var aboveBundle = faceComponents(gapLevel(g + 1));
    var above = aboveBundle.comps;
    var aboveCompOfTet = aboveBundle.compOfTet;

    var bToA = below.map(function () { return []; });
    var aToB = above.map(function () { return []; });
    var uf = unionFind(below.length + above.length);

    // Lineage matching by shared tetrahedra: a tet present in both adjacent
    // rule-level components is the same evolving patch.  Look each below
    // tet up in the above component map (O(total below tets)).
    for (var bi = 0; bi < below.length; ++bi) {
      var overlap = new Map();
      var belowTets = below[bi];
      for (var ti = 0; ti < belowTets.length; ++ti) {
        var aiHit = aboveCompOfTet[belowTets[ti]];
        if (aiHit >= 0) overlap.set(aiHit, (overlap.get(aiHit) || 0) + 1);
      }
      overlap.forEach(function (_count, ai) {
        bToA[bi].push(ai);
        aToB[ai].push(bi);
        uf.union(bi, below.length + ai);
      });
    }

    // Connected lineage groups across this event boundary.
    var groupMap = new Map();
    function groupOf(idx) {
      var root = uf.find(idx);
      var grp = groupMap.get(root);
      if (!grp) { grp = { bs: [], as: [] }; groupMap.set(root, grp); }
      return grp;
    }
    for (bi = 0; bi < below.length; ++bi) groupOf(bi).bs.push(bi);
    for (var aiGroup = 0; aiGroup < above.length; ++aiGroup) groupOf(below.length + aiGroup).as.push(aiGroup);

    var nextAssign = new Array(above.length);
    groupMap.forEach(function (grp) {
      var bs = grp.bs, as = grp.as;
      var oneToOne = bs.length === 1 && as.length === 1 &&
        bToA[bs[0]].length === 1 && aToB[as[0]].length === 1;

      if (oneToOne) {
        // Ordinary degree-two continuation: the same pruned arc survives.
        var arcId = previousAssign[bs[0]];
        var contTets = above[as[0]];
        for (var ct = 0; ct < contTets.length; ++ct) lifecycle[arcId].tets.add(contTets[ct]);
        nextAssign[as[0]] = arcId;
        return;
      }

      // Critical event at `eventNode`: merge / split / birth / death.
      for (var a2 = 0; a2 < as.length; ++a2) {
        var aboveIndex = as[a2];
        var bis = aToB[aboveIndex];
        if (bis.length === 0) {
          // New component born at this node (local minimum / boundary birth).
          lifecycle.push({ lo: eventNode, hi: -1, tets: new Set(above[aboveIndex]) });
          nextAssign[aboveIndex] = lifecycle.length - 1;
        } else {
          // One or more lower lineages end at this node...
          for (var b2 = 0; b2 < bis.length; ++b2) {
            lifecycle[previousAssign[bis[b2]]].hi = eventNode;
          }
          // ...and the upper lineage(s) start fresh arcs at this node.
          lifecycle.push({ lo: eventNode, hi: -1, tets: new Set(above[aboveIndex]) });
          nextAssign[aboveIndex] = lifecycle.length - 1;
        }
      }
      for (var b3 = 0; b3 < bs.length; ++b3) {
        var belowIndex = bs[b3];
        if (bToA[belowIndex].length === 0) {
          // Component dies at this node (local maximum / boundary death).
          lifecycle[previousAssign[belowIndex]].hi = eventNode;
        }
      }
    });

    previous = above;
    previousAssign = nextAssign;
  }

  // The highest sample value is the terminal event for the last gap.
  var globalMaxNode = sorted[sampleCount - 1];
  for (var pa = 0; pa < previousAssign.length; ++pa) {
    lifecycle[previousAssign[pa]].hi = globalMaxNode;
  }

  // ------------------------------------------------------------------
  // Finalize pruned arcs: orient low/high by value, order arc ids by
  // (low value, high value) as contracted, and freeze tet attribution.
  // ------------------------------------------------------------------
  var rawArcs = [];
  var nodeIdSet = new Set();
  for (var li = 0; li < lifecycle.length; ++li) {
    var rec = lifecycle[li];
    if (rec.hi === -1) rec.hi = globalMaxNode; // defensive; normally closed
    var lowNode = rec.lo, highNode = rec.hi;
    if (V[lowNode] > V[highNode]) { var tmp = lowNode; lowNode = highNode; highNode = tmp; }
    rawArcs.push({ low: lowNode, high: highNode, tets: rec.tets });
    nodeIdSet.add(lowNode);
    nodeIdSet.add(highNode);
  }
  rawArcs.sort(function (a, b) {
    return V[a.low] - V[b.low] ||
           V[a.high] - V[b.high] ||
           a.low - b.low || a.high - b.high;
  });

  var nodes = Array.from(nodeIdSet).sort(function (a, b) { return a - b; }).map(function (id) {
    return { id: id, vertex: id, value: V[id] };
  });

  var arcs = rawArcs.map(function (a, id) {
    return { id: id, low: a.low, high: a.high };
  });
  var arcTetrahedra = rawArcs.map(function (a) {
    return Array.from(a.tets).sort(function (x, y) { return x - y; });
  });

  // ------------------------------------------------------------------
  // Last successful query statistics (initial / empty state is zero).
  // ------------------------------------------------------------------
  var lastStats = {
    sampleCount: sampleCount,
    tetrahedronCount: tetrahedronCount,
    queryTetrahedra: 0,
    emittedCells: 0,
    queryTetrahedronIds: []
  };

  function tree() {
    return {
      nodes: nodes.map(function (n) { return { id: n.id, vertex: n.vertex, value: n.value }; }),
      arcs: arcs.map(function (a) { return { id: a.id, low: a.low, high: a.high }; })
    };
  }

  function stats() {
    return {
      sampleCount: lastStats.sampleCount,
      tetrahedronCount: lastStats.tetrahedronCount,
      queryTetrahedra: lastStats.queryTetrahedra,
      emittedCells: lastStats.emittedCells,
      queryTetrahedronIds: lastStats.queryTetrahedronIds.slice()
    };
  }

  function slice(level, arcIds) {
    // ---- Validate everything before touching lastStats / index state ----
    if (typeof level !== "number" || !Number.isFinite(level)) {
      throw new RangeError("slice: level must be a finite number");
    }
    if (valueSet.has(level)) {
      throw new RangeError("slice: level must not equal any sample value");
    }

    var selected = [];
    if (arcIds === undefined) {
      for (var a0 = 0; a0 < arcs.length; ++a0) {
        if (V[arcs[a0].low] < level && level < V[arcs[a0].high]) selected.push(a0);
      }
    } else {
      if (!Array.isArray(arcIds)) {
        throw new RangeError("slice: arcIds must be an array of arc ids or omitted");
      }
      var seenArc = new Set();
      for (var ai0 = 0; ai0 < arcIds.length; ++ai0) {
        var aid = arcIds[ai0];
        if (typeof aid !== "number" || !Number.isInteger(aid) ||
            aid < 0 || aid >= arcs.length) {
          throw new RangeError("slice: arc id is not a valid tree arc: " + aid);
        }
        if (seenArc.has(aid)) continue; // duplicates are deduplicated
        seenArc.add(aid);
        var arc0 = arcs[aid];
        if (!(V[arc0.low] < level && level < V[arc0.high])) {
          throw new RangeError("slice: arc " + aid + " is not active at level " + level);
        }
        selected.push(aid);
      }
    }

    // Working set: the union of tetrahedra attributed to the selected arcs.
    // `owner` tags each tetra with the first selected arc that owns it;
    // co-active arcs never share a crossing tetra at a rule level.
    var owner = new Map();
    var readSet = new Set();
    for (var si = 0; si < selected.length; ++si) {
      var selArc = selected[si];
      var list = arcTetrahedra[selArc];
      for (var li2 = 0; li2 < list.length; ++li2) {
        var tid2 = list[li2];
        readSet.add(tid2);
        if (!owner.has(tid2)) owner.set(tid2, selArc);
      }
    }
    var queryTetrahedronIds = Array.from(readSet).sort(function (x, y) { return x - y; });

    // ---- Extract only the enumerated tetrahedra ----
    var positions = [];
    var positionEdges = [];
    var cells = [];
    var cellArcs = [];
    var cellTetrahedra = [];
    var edgePosition = new Map();

    for (var ri2 = 0; ri2 < queryTetrahedronIds.length; ++ri2) {
      var tetId = queryTetrahedronIds[ri2];
      var q = tetSamples[tetId];
      var mask = tetra.tetraMask(V, q, level);
      var polys = CUT_CASES[mask];
      if (!polys) continue;

      var cellArc = owner.get(tetId);
      for (var pp = 0; pp < polys.length; ++pp) {
        var poly = polys[pp];
        var cell = new Array(poly.length);
        for (var ck = 0; ck < poly.length; ++ck) {
          var edgePair = poly[ck];
          var sA = q[edgePair[0]], sB = q[edgePair[1]];
          var eLo = sA < sB ? sA : sB;
          var eHi = sA < sB ? sB : sA;
          var edgeKey = eLo * sampleCount + eHi;
          var posIndex = edgePosition.get(edgeKey);
          if (posIndex === undefined) {
            posIndex = positions.length;
            edgePosition.set(edgeKey, posIndex);
            var vLo = V[eLo], vHi = V[eHi];
            var t = (level - vLo) / (vHi - vLo);
            var oLo = eLo * 3, oHi = eHi * 3;
            positions.push([
              coords[oLo] + t * (coords[oHi] - coords[oLo]),
              coords[oLo + 1] + t * (coords[oHi + 1] - coords[oLo + 1]),
              coords[oLo + 2] + t * (coords[oHi + 2] - coords[oLo + 2])
            ]);
            positionEdges.push([eLo, eHi]);
          }
          cell[ck] = posIndex;
        }
        cells.push(cell);
        cellArcs.push(cellArc);
        cellTetrahedra.push(tetId);
      }
    }

    // Commit statistics only after a fully successful query.
    lastStats = {
      sampleCount: sampleCount,
      tetrahedronCount: tetrahedronCount,
      queryTetrahedra: queryTetrahedronIds.length,
      emittedCells: cells.length,
      queryTetrahedronIds: queryTetrahedronIds.slice()
    };

    return {
      positions: positions,
      cells: cells,
      positionEdges: positionEdges,
      cellArcs: cellArcs,
      cellTetrahedra: cellTetrahedra
    };
  }

  return { tree: tree, slice: slice, stats: stats };
}

module.exports = { createContourIndex: createContourIndex };
