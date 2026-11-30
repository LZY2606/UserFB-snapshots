/**
 * @module primitiveGeometry
 * @ignore
 */
import { computeSphericalCells } from "../../../utils/spherical-cells.js";
import { icosahedronPolygons } from "../regular/icosahedron.js";

/**
 * @typedef {object} IcosphereCellsOptions
 * @property {number} [radius=0.5]
 * @property {import("../../../../types.js").NonNegativeInteger} [subdivisions=2]
 * @property {"gnomonic" | "spherical"} [projection="gnomonic"]
 */

/**
 * @typedef {object} SphericalCellComplex
 * @property {Float32Array} positions Renderable triangle positions, including
 *   the duplicate vertices introduced by longitude-seam / pole splitting
 * @property {Float32Array} normals
 * @property {Float32Array} uvs Longitude/latitude uvs, continuous within each
 *   emitted triangle
 * @property {Uint8Array | Uint16Array | Uint32Array} cells Render triangle
 *   indices
 * @property {number} cellCount One cell per unique icosphere vertex, taken
 *   before seam splitting
 * @property {number[]} cellAreas Unit-sphere area (solid angle) of every cell,
 *   computed from the great-circle arcs bounding it rather than planar areas
 * @property {number[][]} cellNeighbors Distinct adjacent cell numbers: the
 *   cells sharing a common edge
 * @property {Uint32Array[]} cellTriangleIndices Render triangle indices, per
 *   cell, into `cells`; seam-split triangles still point at one cell
 * @property {number[][]} cellBoundaries Cyclic outline loops per cell over the
 *   welded (pre-seam-split) vertex indices: alternating edge midpoints and
 *   subdivided-triangle face centers
 */

/**
 * A renderable sphere partition into one spherical cell per unique vertex of
 * the subdivided icosahedron (the vertices that exist before the longitude
 * seam splits them). Each subdivided triangle contributes three small quads
 * joining its corners to the spherical midpoints of its edges and its
 * normalized face center; the quads around a vertex chain into that cell's
 * outline. The midpoint of every edge shared by two triangles is synthesized
 * once and welded, so common edges have one owning pair of cells.
 *
 * Keeps the icosphere's radius and projection sampling and never derives
 * connectivity from rendered uv values.
 *
 * @param {IcosphereCellsOptions} [options={}]
 * @returns {SphericalCellComplex}
 */
export function icosphereCells({
  radius = 0.5,
  subdivisions = 2,
  projection,
} = {}) {
  return computeSphericalCells(icosahedronPolygons({ radius }), {
    radius,
    subdivisions,
    sphericalProjection: projection === "spherical",
  });
}
