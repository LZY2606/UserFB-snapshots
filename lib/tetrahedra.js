/**
 * Shared tetrahedralization of a cubic grid cell and Marching-Tetrahedra
 * cut primitives.
 *
 * The six tetrahedra below are the same decomposition used by the original
 * `marchingTetrahedra` entry (the split around the cube diagonal 0-6).  The
 * cut-case table is transcribed from that implementation's oriented switch:
 * every polygon is an ordered list of tetra-edge corners, each corner given
 * as a pair of tetra-local vertex slots `[a, b]` in the exact argument order
 * of the original `interp(T[a], T[b])` calls, so the emitted winding is
 * preserved by both the legacy entry and the contour-index path.
 */
"use strict";

// Cube corner numbering (x is the least significant bit, then y, then z):
//   0=(0,0,0) 1=(1,0,0) 2=(1,1,0) 3=(0,1,0)
//   4=(0,0,1) 5=(1,0,1) 6=(1,1,1) 7=(0,1,1)
var CUBE_VERTICES = [
  [0, 0, 0],
  [1, 0, 0],
  [1, 1, 0],
  [0, 1, 0],
  [0, 0, 1],
  [1, 0, 1],
  [1, 1, 1],
  [0, 1, 1]
];

// Six tetrahedra per cube, each entry is four cube-corner indices.
var TETRA_LIST = [
  [0, 2, 3, 7],
  [0, 6, 2, 7],
  [0, 4, 6, 7],
  [0, 6, 1, 2],
  [0, 1, 6, 4],
  [5, 6, 1, 4]
];

// Cut cases indexed by the 4-bit mask where bit k is set when tetra slot k
// is on the negative side (value < level).  `null` means no cut (mask 0x00
// and 0x0F).  Each non-null entry holds one polygon: an ordered array of
// edge-corner slot pairs.  A triangle has 3 corners, a quad 4.
var TETRA_CUT_CASES = [
  null, // 0x00
  [[[0, 1], [0, 2], [0, 3]]], // 0x01: slot 0 alone negative
  [[[1, 0], [1, 3], [1, 2]]], // 0x02: slot 1 alone negative
  [[[1, 2], [0, 2], [0, 3], [1, 3]]], // 0x03
  [[[2, 0], [2, 1], [2, 3]]], // 0x04: slot 2 alone negative
  [[[0, 1], [1, 2], [2, 3], [0, 3]]], // 0x05
  [[[2, 3], [0, 2], [0, 1], [1, 3]]], // 0x06
  [[[3, 0], [3, 1], [3, 2]]], // 0x07: slot 3 alone positive
  [[[3, 0], [3, 2], [3, 1]]], // 0x08: slot 3 alone negative
  [[[2, 3], [1, 3], [0, 1], [0, 2]]], // 0x09
  [[[0, 1], [0, 3], [2, 3], [1, 2]]], // 0x0A
  [[[2, 0], [2, 3], [2, 1]]], // 0x0B: slot 2 alone positive
  [[[1, 2], [1, 3], [0, 3], [0, 2]]], // 0x0C
  [[[1, 0], [1, 2], [1, 3]]], // 0x0D: slot 1 alone positive
  [[[0, 1], [0, 3], [0, 2]]], // 0x0E: slot 0 alone positive
  null // 0x0F
];

// Global x-fastest sample index of a lattice coordinate.
function sampleIndex(x, y, z, nx, ny) {
  return x + nx * (y + ny * z);
}

// Physical coordinate of a lattice sample, using the legacy convention
// lo + (hi - lo) * latticeIndex / dims (note the divisor is dims, the
// number of sample points, not dims - 1).
function samplePosition(sampleId, dims, bounds, out) {
  var nx = dims[0], ny = dims[1];
  var x = sampleId % nx;
  var y = Math.floor(sampleId / nx) % ny;
  var z = Math.floor(sampleId / (nx * ny));
  out[0] = bounds[0][0] + (bounds[1][0] - bounds[0][0]) * x / nx;
  out[1] = bounds[0][1] + (bounds[1][1] - bounds[0][1]) * y / ny;
  out[2] = bounds[0][2] + (bounds[1][2] - bounds[0][2]) * z / dims[2];
  return out;
}

// The 4 global sample ids of tetrahedron `tetraId` (cube cells are numbered
// x-fastest over the (dims-1)^3 cell grid and each cube contributes 6 tets).
function tetraSampleIds(tetraId, dims) {
  var nx = dims[0], ny = dims[1], nz = dims[2];
  var cnx = nx - 1, cny = ny - 1;
  var cubeId = Math.floor(tetraId / 6);
  var t = tetraId % 6;
  var cx = cubeId % cnx;
  var cy = Math.floor(cubeId / cnx) % cny;
  var cz = Math.floor(cubeId / (cnx * cny));
  var T = TETRA_LIST[t];
  var q = [0, 0, 0, 0];
  for (var k = 0; k < 4; ++k) {
    var c = T[k];
    var off = CUBE_VERTICES[c];
    q[k] = sampleIndex(cx + off[0], cy + off[1], cz + off[2], nx, ny);
  }
  return q;
}

// Cut mask for one tetra given its four field values and a level.
function tetraMask(values, q, level) {
  var mask = 0;
  if (values[q[0]] < level) mask |= 1;
  if (values[q[1]] < level) mask |= 2;
  if (values[q[2]] < level) mask |= 4;
  if (values[q[3]] < level) mask |= 8;
  return mask;
}

module.exports = {
  CUBE_VERTICES: CUBE_VERTICES,
  TETRA_LIST: TETRA_LIST,
  TETRA_CUT_CASES: TETRA_CUT_CASES,
  sampleIndex: sampleIndex,
  samplePosition: samplePosition,
  tetraSampleIds: tetraSampleIds,
  tetraMask: tetraMask
};
