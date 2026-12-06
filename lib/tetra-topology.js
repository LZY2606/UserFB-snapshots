'use strict';

/**
 * Shared six-tetrahedron subdivision of a cubic cell and the tetrahedron
 * cut-surface primitives used by both the legacy `marchingTetrahedra` entry
 * and the contour-tree index (`lib/contour-index.js`).
 *
 * The subdivision is the exact one from the original Marching Tetrahedra
 * implementation: the eight cube corners keep the original ordering (note that
 * slot 6 is [1,1,1] and slot 7 is [0,1,1]) and each cube is split into the
 * same six tetrahedra (`TETRA_LIST`).  Sample arrays use the x-fastest layout
 * `id = x + nx * (y + ny * z)`, so cube slots are mapped to sample ids through
 * their corner offsets rather than by slot number.
 */

// Cube corner offsets in the original MT ordering.
var CUBE_CORNERS = [
  [0, 0, 0], // 0
  [1, 0, 0], // 1
  [1, 1, 0], // 2
  [0, 1, 0], // 3
  [0, 0, 1], // 4
  [1, 0, 1], // 5
  [1, 1, 1], // 6
  [0, 1, 1]  // 7
];

// Six tetrahedra per cube, each listed as four CUBE_CORNERS slot indices.
var TETRA_LIST = [
  [0, 2, 3, 7],
  [0, 6, 2, 7],
  [0, 4, 6, 7],
  [0, 6, 1, 2],
  [0, 1, 6, 4],
  [5, 6, 1, 4]
];

/**
 * Cut-face table indexed by the 4-bit tetra mask (bit k set when tetra-local
 * vertex k is below the level, matching the original `grid[T[k]] < 0` test).
 *
 * Each entry is either `null` (no cut, masks 0x00/0x0F) or one cut cell given
 * as an ordered list of edge records `[a, b]` (tetra-local vertex indices).
 * The records are in the exact emission order of the original MT switch, so
 * driving the legacy interpolator through this table reproduces the original
 * vertex order and winding; the contour index reuses the same records with
 * shared global edge identity.
 */
var TETRA_CUT_FACES = [
  null,                                  // 0x00
  [[0, 1], [0, 2], [0, 3]],              // 0x01
  [[1, 0], [1, 3], [1, 2]],              // 0x02
  [[1, 2], [0, 2], [0, 3], [1, 3]],      // 0x03
  [[2, 0], [2, 1], [2, 3]],              // 0x04
  [[0, 1], [1, 2], [2, 3], [0, 3]],      // 0x05
  [[2, 3], [0, 2], [0, 1], [1, 3]],      // 0x06
  [[3, 0], [3, 1], [3, 2]],              // 0x07
  [[3, 0], [3, 2], [3, 1]],              // 0x08
  [[2, 3], [1, 3], [0, 1], [0, 2]],      // 0x09
  [[0, 1], [0, 3], [2, 3], [1, 2]],      // 0x0A
  [[2, 0], [2, 3], [2, 1]],              // 0x0B
  [[1, 2], [1, 3], [0, 3], [0, 2]],      // 0x0C
  [[1, 0], [1, 2], [1, 3]],              // 0x0D
  [[0, 1], [0, 3], [0, 2]],              // 0x0E
  null                                   // 0x0F
];

function cellDims(dims) {
  return [dims[0] - 1, dims[1] - 1, dims[2] - 1];
}

// Dense x-fastest id of a cubic cell: cx + (nx-1) * (cy + (ny-1) * cz).
function cellId(dims, cx, cy, cz) {
  var nx = dims[0] - 1;
  var ny = dims[1] - 1;
  return cx + nx * (cy + ny * cz);
}

function tetrahedronCount(dims) {
  return 6 * (dims[0] - 1) * (dims[1] - 1) * (dims[2] - 1);
}

// Sample id of cube slot `slot` inside the cell whose low corner is (cx,cy,cz).
function cubeSampleId(dims, cx, cy, cz, slot) {
  var o = CUBE_CORNERS[slot];
  var x = cx + o[0];
  var y = cy + o[1];
  var z = cz + o[2];
  return x + dims[0] * (y + dims[1] * z);
}

// Grid-index coordinates of an x-fastest sample id.
function sampleCoords(dims, id) {
  return [
    id % dims[0],
    Math.floor(id / dims[0]) % dims[1],
    Math.floor(id / (dims[0] * dims[1]))
  ];
}

// Canonical key for an undirected edge between two sample ids.
function edgeKey(sampleCount, u, v) {
  return u < v ? u * sampleCount + v : v * sampleCount + u;
}

function decodeEdgeKey(sampleCount, key) {
  var u = Math.floor(key / sampleCount);
  var v = key % sampleCount;
  return u < v ? [u, v] : [v, u];
}

// Library coordinate convention: lo + (hi-lo) * gridIndex / dims.
function mapGridCoord(bounds, dims, axis, gridCoord) {
  return bounds[0][axis] + (bounds[1][axis] - bounds[0][axis]) * gridCoord / dims[axis];
}

/**
 * Position of the linear root of `level` on the tetra edge (u,v).  Values are
 * the piecewise-linear field at the samples; the root parameter is measured
 * along the canonical (low-id -> high-id) edge, so the result is independent
 * of the order in which a cut record names the endpoints.
 */
function edgeRootPosition(dims, bounds, values, u, v, level) {
  var a = u < v ? u : v;
  var b = u < v ? v : u;
  var va = values[a];
  var vb = values[b];
  var t = (level - va) / (vb - va);
  var ca = sampleCoords(dims, a);
  var cb = sampleCoords(dims, b);
  var position = [0, 0, 0];
  for (var axis = 0; axis < 3; ++axis) {
    var gridCoord = ca[axis] + t * (cb[axis] - ca[axis]);
    position[axis] = mapGridCoord(bounds, dims, axis, gridCoord);
  }
  return position;
}

/**
 * Enumerate every tetrahedron of the complex.  `callback(tetraId, info)` where
 * tetraId = denseCellId * 6 + tetraListIndex and info holds the cell origin,
 * the tetra list index and the four global sample ids of its corners.
 */
function forEachTetra(dims, callback) {
  var cd = cellDims(dims);
  var cxMax = cd[0], cyMax = cd[1], czMax = cd[2];
  var tid = 0;
  for (var cz = 0; cz < czMax; ++cz) {
    for (var cy = 0; cy < cyMax; ++cy) {
      for (var cx = 0; cx < cxMax; ++cx) {
        var cid = cellId(dims, cx, cy, cz);
        var cubeSamples = new Array(8);
        for (var slot = 0; slot < 8; ++slot) {
          cubeSamples[slot] = cubeSampleId(dims, cx, cy, cz, slot);
        }
        for (var ti = 0; ti < TETRA_LIST.length; ++ti) {
          var tetra = TETRA_LIST[ti];
          var corners = [
            cubeSamples[tetra[0]],
            cubeSamples[tetra[1]],
            cubeSamples[tetra[2]],
            cubeSamples[tetra[3]]
          ];
          callback(cid * 6 + ti, {
            cid: cid,
            cx: cx,
            cy: cy,
            cz: cz,
            tetraIndex: ti,
            corners: corners
          });
          ++tid;
        }
      }
    }
  }
  return tid;
}

module.exports = {
  CUBE_CORNERS: CUBE_CORNERS,
  TETRA_LIST: TETRA_LIST,
  TETRA_CUT_FACES: TETRA_CUT_FACES,
  cellDims: cellDims,
  cellId: cellId,
  tetrahedronCount: tetrahedronCount,
  cubeSampleId: cubeSampleId,
  sampleCoords: sampleCoords,
  edgeKey: edgeKey,
  decodeEdgeKey: decodeEdgeKey,
  mapGridCoord: mapGridCoord,
  edgeRootPosition: edgeRootPosition,
  forEachTetra: forEachTetra
};
