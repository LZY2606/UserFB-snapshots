/**
 * @module utils
 * @ignore
 */

import { getCellsTypedArray, normalize, slerp, slerpTriangle } from "./common.js";
import { splitSeam } from "./seam.js";

const TAU = Math.PI * 2;
const MAX_VERTICES = 1e7;

// Distance of a uv v-coordinate from 0 or 1 below which a vertex counts as a pole
const POLE_EPSILON = 1e-5;

const isPoleUV = (v) => v < POLE_EPSILON || v > 1 - POLE_EPSILON;

/**
 * Longitude/latitude uv of a unit direction, matching `mappings.spherical`.
 *
 * @private
 */
function sphericalUV(n) {
  return [
    -Math.atan2(n[2], n[0]) / TAU + 0.5,
    Math.asin(Math.min(1, Math.max(-1, n[1]))) / Math.PI + 0.5,
  ];
}

/**
 * Undirected seed edge key, identical to the one used by `computePolyhedron`.
 *
 * @private
 */
const seedEdgeKey = (a, b, numSeedVertices) =>
  a < b ? a * numSeedVertices + b : b * numSeedVertices + a;

/**
 * Spherical (solid-angle) area of the unit-sphere triangle with corners a, b,
 * c: Girard's theorem, E = A + B + C - PI. Interior angles come from the
 * normalized tangents of the great-circle arcs at each corner. No planar
 * approximation.
 *
 * @private
 */
function sphericalTriangleArea(a, b, c) {
  const angleAt = (p, q, r) => {
    const dotQ = q[0] * p[0] + q[1] * p[1] + q[2] * p[2];
    const dotR = r[0] * p[0] + r[1] * p[1] + r[2] * p[2];
    // Tangents of the arcs p->q and p->r at p
    const tq = normalize([
      q[0] - p[0] * dotQ,
      q[1] - p[1] * dotQ,
      q[2] - p[2] * dotQ,
    ]);
    const tr = normalize([
      r[0] - p[0] * dotR,
      r[1] - p[1] * dotR,
      r[2] - p[2] * dotR,
    ]);
    return Math.acos(
      Math.min(1, Math.max(-1, tq[0] * tr[0] + tq[1] * tr[1] + tq[2] * tr[2])),
    );
  };

  const excess =
    angleAt(a, b, c) + angleAt(b, c, a) + angleAt(c, a, b) - Math.PI;
  return excess > 0 ? excess : 0;
}

/**
 * Sphere partition into one cell per unique vertex of a subdivided, projected
 * triangle mesh (the vertices that exist *before* longitude-seam splitting).
 *
 * For every subdivided triangle its three edge spherical midpoints and its
 * normalized face center join each corner into one small quad; the quads
 * sharing a corner chain into that corner cell's cyclic outline. A midpoint on
 * an edge shared by two triangles is synthesized once and welded, so each
 * common edge is owned by exactly the two cells on its sides.
 *
 * All connectivity comes from subdivision topology — never from rendered uv
 * values. `splitSeam` then duplicates vertices along the longitude wrap and at
 * the poles, and every emitted triangle keeps pointing at its single cell.
 *
 * @private
 * @param {import("../../types.js").PolygonalComplex} seed Positions with radius
 *   baked in, and CCW triangular faces
 * @param {object} options
 * @param {number} options.radius Sphere radius
 * @param {number} options.subdivisions Barycentric subdivisions per triangle
 * @param {boolean} [options.sphericalProjection=false] Subdivide along great
 *   circles instead of flat barycentric then projecting
 * @returns {object}
 * @returns {Float32Array} returns.positions
 * @returns {Float32Array} returns.normals
 * @returns {Float32Array} returns.uvs
 * @returns {Uint8Array|Uint16Array|Uint32Array} returns.cells
 * @returns {number} returns.cellCount
 * @returns {number[]} returns.cellAreas Unit-sphere solid angle of every cell
 * @returns {number[][]} returns.cellNeighbors Distinct adjacent cell numbers
 * @returns {Uint32Array[]} returns.cellTriangleIndices Render triangle index,
 *   per cell, into the seam-split `cells` array
 * @returns {number[][]} returns.cellBoundaries Cyclic outline loops, per cell,
 *   over the welded (pre-seam-split) vertex indices
 */
export function computeSphericalCells(
  { positions: seedPositions, cells: seedCells },
  { radius, subdivisions, sphericalProjection = false },
) {
  const S = subdivisions + 1; // samples per seed-triangle edge
  const numSeedVertices = seedPositions.length / 3;

  const unitSeed = Array.from({ length: numSeedVertices }, (_, seed) =>
    normalize([
      seedPositions[seed * 3],
      seedPositions[seed * 3 + 1],
      seedPositions[seed * 3 + 2],
    ]),
  );

  // ---- Primal mesh: every unique subdivision vertex gets one cell id ----
  const vertexKeyToId = new Map();
  const vertexNormals = [];

  const registerVertex = (key, normal) => {
    const existing = vertexKeyToId.get(key);
    if (existing !== undefined) return existing;
    const id = vertexNormals.length;
    vertexKeyToId.set(key, id);
    vertexNormals.push(normal);
    return id;
  };

  // Flat barycentric sample of the raw seed positions, then projected. Mirrors
  // barycentricPoint + the normalization inside computePolyhedron's addVertex.
  const projectFlat = (a, b, c, i, j) => {
    const k = S - i - j;
    return normalize([
      (k * seedPositions[a * 3] +
        i * seedPositions[b * 3] +
        j * seedPositions[c * 3]) /
        S,
      (k * seedPositions[a * 3 + 1] +
        i * seedPositions[b * 3 + 1] +
        j * seedPositions[c * 3 + 1]) /
        S,
      (k * seedPositions[a * 3 + 2] +
        i * seedPositions[b * 3 + 2] +
        j * seedPositions[c * 3 + 2]) /
        S,
    ]);
  };

  // Subdivision sample of a seed edge, step counted from the low seed index so
  // both faces sharing the edge weld onto the same key and normal.
  const edgeSample = (lo, hi, step) => {
    const key = `e:${seedEdgeKey(lo, hi, numSeedVertices)}:${step}`;
    const existing = vertexKeyToId.get(key);
    if (existing !== undefined) return existing;

    const t = step / S;
    let normal;
    if (sphericalProjection) {
      normal = slerp(unitSeed[lo], unitSeed[hi], t);
    } else {
      const t1 = 1 - t;
      normal = normalize([
        t1 * seedPositions[lo * 3] + t * seedPositions[hi * 3],
        t1 * seedPositions[lo * 3 + 1] + t * seedPositions[hi * 3 + 1],
        t1 * seedPositions[lo * 3 + 2] + t * seedPositions[hi * 3 + 2],
      ]);
    }
    return registerVertex(key, normal);
  };

  // Oriented (a -> b) edge sample at grid step `step` from a.
  const orientedEdgeSample = (a, b, step) => {
    const lo = Math.min(a, b);
    const hi = Math.max(a, b);
    return a === lo ? edgeSample(lo, hi, step) : edgeSample(lo, hi, S - step);
  };

  const smallTriangles = [];
  const neighborSets = [];
  const ensureNeighborSet = (id) =>
    (neighborSets[id] ??= new Set());

  seedCells.forEach((face, faceIndex) => {
    // Icosahedron faces are triangles; the fan loop keeps the door open for
    // triangulated n-gon seeds with no diagonal sharing (n === 3 here).
    for (let t = 0; t < face.length - 2; t++) {
      const a = face[0];
      const b = face[t + 1];
      const c = face[t + 2];

      const gridPoint = (i, j) => {
        if (i === 0 && j === 0) {
          return registerVertex(`c:${a}`, unitSeed[a]);
        }
        if (i === S && j === 0) {
          return registerVertex(`c:${b}`, unitSeed[b]);
        }
        if (i === 0 && j === S) {
          return registerVertex(`c:${c}`, unitSeed[c]);
        }
        if (j === 0) return orientedEdgeSample(a, b, i);
        if (i === 0) return orientedEdgeSample(a, c, j);
        if (i + j === S) return orientedEdgeSample(b, c, S - i);

        const key = `i:${faceIndex}:${t}:${i}:${j}`;
        const normal = sphericalProjection
          ? slerpTriangle(unitSeed[a], unitSeed[b], unitSeed[c], i / S, j / S)
          : projectFlat(a, b, c, i, j);
        return registerVertex(key, normal);
      };

      // Same S x S barycentric grid and winding as computePolyhedron.emitGrid
      for (let i = 0; i < S; i++) {
        for (let j = 0; j <= S - 1 - i; j++) {
          const t1 = [gridPoint(i, j), gridPoint(i + 1, j), gridPoint(i, j + 1)];
          smallTriangles.push(t1);
          if (i + j < S - 1) {
            smallTriangles.push([
              gridPoint(i + 1, j),
              gridPoint(i + 1, j + 1),
              gridPoint(i, j + 1),
            ]);
          }
        }
      }
    }
  });

  const cellCount = vertexNormals.length;
  for (const [a, b, c] of smallTriangles) {
    ensureNeighborSet(a);
    ensureNeighborSet(b);
    ensureNeighborSet(c);
    neighborSets[a].add(b).add(c);
    neighborSets[b].add(a).add(c);
    neighborSets[c].add(a).add(b);
  }

  // ---- Dual mesh: one spherical midpoint per primal edge, one normalized
  // face center per subdivided triangle; three corner quads per triangle ----
  const dualKeyToId = new Map();
  const dualNormals = [];

  const registerDual = (key, normal) => {
    const existing = dualKeyToId.get(key);
    if (existing !== undefined) return existing;
    const id = cellCount + dualNormals.length;
    dualKeyToId.set(key, id);
    dualNormals.push(normal);
    return id;
  };

  const midpoint = (u, v) => {
    const lo = Math.min(u, v);
    const hi = Math.max(u, v);
    return registerDual(
      `m:${lo}:${hi}`,
      normalize([
        vertexNormals[lo][0] + vertexNormals[hi][0],
        vertexNormals[lo][1] + vertexNormals[hi][1],
        vertexNormals[lo][2] + vertexNormals[hi][2],
      ]),
    );
  };

  // Quads as [cell, outgoing midpoint, face center, incoming midpoint], CCW
  // seen from outside the sphere.
  const quads = [];
  smallTriangles.forEach(([a, b, c], triIndex) => {
    const g = registerDual(
      `g:${triIndex}`,
      normalize([
        vertexNormals[a][0] + vertexNormals[b][0] + vertexNormals[c][0],
        vertexNormals[a][1] + vertexNormals[b][1] + vertexNormals[c][1],
        vertexNormals[a][2] + vertexNormals[b][2] + vertexNormals[c][2],
      ]),
    );
    const mAB = midpoint(a, b);
    const mBC = midpoint(b, c);
    const mCA = midpoint(c, a);
    quads.push({ cell: a, out: mAB, g, into: mCA });
    quads.push({ cell: b, out: mBC, g, into: mAB });
    quads.push({ cell: c, out: mCA, g, into: mBC });
  });

  const allNormals = [...vertexNormals, ...dualNormals];
  const numVertices = allNormals.length;

  if (numVertices > MAX_VERTICES) {
    throw new Error(
      `subdivisions ${subdivisions} would produce ${numVertices} cell vertices; reduce subdivisions.`,
    );
  }

  const positions = new Float32Array(numVertices * 3);
  const normals = new Float32Array(numVertices * 3);
  const uvs = new Float32Array(numVertices * 2);
  allNormals.forEach((n, index) => {
    positions[index * 3] = n[0] * radius;
    positions[index * 3 + 1] = n[1] * radius;
    positions[index * 3 + 2] = n[2] * radius;
    normals[index * 3] = n[0];
    normals[index * 3 + 1] = n[1];
    normals[index * 3 + 2] = n[2];
    const [u, v] = sphericalUV(n);
    uvs[index * 2] = u;
    uvs[index * 2 + 1] = v;
  });

  // Solid angle per cell from the great-circle arcs bounding its quads.
  const cellAreas = new Array(cellCount).fill(0);
  const triangleCells = [];
  const rawCells = [];
  const addTriangle = (a, b, c, cell) => {
    rawCells.push(a, b, c);
    triangleCells.push(cell);
  };

  for (const { cell, out, g, into } of quads) {
    const v = allNormals[cell];
    cellAreas[cell] +=
      sphericalTriangleArea(v, allNormals[out], allNormals[g]) +
      sphericalTriangleArea(v, allNormals[g], allNormals[into]);

    addTriangle(cell, out, g, cell);
    addTriangle(cell, g, into, cell);
  }

  const cells = new (getCellsTypedArray(numVertices))(rawCells.length);
  cells.set(rawCells);

  // Same longitude/pole split as the icosphere pipeline: duplicated render
  // vertices only; triangle count and per-triangle cell identity survive.
  const split = splitSeam(
    { positions, normals, uvs, cells },
    { isPole: (index) => isPoleUV(uvs[index * 2 + 1]) },
  );

  const cellTriangleIndices = Array.from({ length: cellCount }, () => []);
  for (let t = 0; t < triangleCells.length; t++) {
    cellTriangleIndices[triangleCells[t]].push(t);
  }

  // Cyclic outline per cell: walk quads by chaining each incoming midpoint to
  // the next quad's outgoing one. Indices are welded, pre-seam-split.
  const quadsByCell = Array.from({ length: cellCount }, () => []);
  for (const quad of quads) quadsByCell[quad.cell].push(quad);

  const cellBoundaries = quadsByCell.map((cellQuads) => {
    const byOutgoing = new Map();
    for (const quad of cellQuads) byOutgoing.set(quad.out, quad);

    const loop = [];
    let quad = cellQuads[0];
    for (let visited = 0; visited < cellQuads.length; visited++) {
      loop.push(quad.out, quad.g);
      quad = byOutgoing.get(quad.into);
    }
    return loop;
  });

  return {
    positions: split.positions,
    normals: split.normals,
    uvs: split.uvs,
    cells: split.cells,
    cellCount,
    cellAreas,
    cellNeighbors: neighborSets.map((set) =>
      [...set].sort((a, b) => a - b),
    ),
    cellTriangleIndices: cellTriangleIndices.map((list) =>
      Uint32Array.from(list),
    ),
    cellBoundaries,
  };
}
