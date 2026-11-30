import {icosphere, icosphereCells, utils} from "../index.js";
import {octahedronPolygons} from "../src/solid/polyhedra/regular/octahedron.js";

const TAU = Math.PI * 2;

// Unique icosphere vertices before longitude-seam splitting:
// 12 corners + 30(S-1) edge samples + 20(S-1)(S-2)/2 interior samples
const preSplitVertexCount = (subdivisions) => {
  const S = subdivisions + 1;
  return 12 + 30 * (S - 1) + (20 * (S - 1) * (S - 2)) / 2;
};

const directionKey = (positions, index) => {
  const l =
    Math.hypot(
      positions[index * 3],
      positions[index * 3 + 1],
      positions[index * 3 + 2],
    ) || 1;
  return [
    positions[index * 3] / l,
    positions[index * 3 + 1] / l,
    positions[index * 3 + 2] / l,
  ]
    .map((x) => Math.round(x * 1e6))
    .join(",");
};

const directionSet = (positions) => {
  const set = new Set();
  for (let i = 0; i < positions.length / 3; i++) set.add(directionKey(positions, i));
  return set;
};

const SUBDIVISIONS = [0, 1, 2, 3];

export const cases = {
  // Cell identity: one cell per pre-split unique vertex, solid-angle areas
  // summing to the whole sphere, and every common edge owned by exactly two
  // cells whose triangle sets are independently selectable.
  partition(check) {
    for (const subdivisions of SUBDIVISIONS) {
      const partition = icosphereCells({radius: 1, subdivisions});
      const S = subdivisions + 1;

      check(
        partition.cellCount === preSplitVertexCount(subdivisions),
        `sub${subdivisions}: one cell per pre-seam-split vertex`,
      );

      const totalArea = partition.cellAreas.reduce((sum, area) => sum + area, 0);
      check(
        Math.abs(totalArea - TAU * 2) < 1e-9,
        `sub${subdivisions}: cell areas cover the 4*pi sphere`,
      );
      check(
        partition.cellAreas.every((area) => area > 0),
        `sub${subdivisions}: every cell has positive solid-angle area`,
      );

      // Girard solid angles, not planar triangle areas: a planar summation of
      // the same render triangles stays strictly below the 4*pi total.
      let planarTotal = 0;
      for (let t = 0; t < partition.cells.length; t += 3) {
        const [a, b, c] = [
          partition.cells[t],
          partition.cells[t + 1],
          partition.cells[t + 2],
        ];
        const ux = partition.positions[b * 3] - partition.positions[a * 3];
        const uy = partition.positions[b * 3 + 1] - partition.positions[a * 3 + 1];
        const uz = partition.positions[b * 3 + 2] - partition.positions[a * 3 + 2];
        const vx = partition.positions[c * 3] - partition.positions[a * 3];
        const vy = partition.positions[c * 3 + 1] - partition.positions[a * 3 + 1];
        const vz = partition.positions[c * 3 + 2] - partition.positions[a * 3 + 2];
        planarTotal +=
          0.5 * Math.hypot(uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx);
      }
      check(
        planarTotal < totalArea - 1e-6,
        `sub${subdivisions}: area is spherical solid angle, not planar area`,
      );

      // Every undirected neighbor pair appears from both sides, once each, and
      // the pair count matches the primal mesh's edge count 30*S^2.
      const pairCounts = new Map();
      for (let cell = 0; cell < partition.cellCount; cell++) {
        for (const neighbor of partition.cellNeighbors[cell]) {
          const key = cell < neighbor ? `${cell}:${neighbor}` : `${neighbor}:${cell}`;
          pairCounts.set(key, (pairCounts.get(key) ?? 0) + 1);
        }
      }
      check(
        [...pairCounts.values()].every((count) => count === 2),
        `sub${subdivisions}: every common edge belongs to exactly two cells`,
      );
      check(
        pairCounts.size === 30 * S * S,
        `sub${subdivisions}: neighbor pairs match the primal edge count`,
      );
      check(
        partition.cellNeighbors.every((neighbors) => neighbors.length >= 5),
        `sub${subdivisions}: every cell keeps its icosahedral neighborhood`,
      );

      // Cell selection: triangle indices partition the render mesh, each used
      // once, and every selected triangle carries its own cell's vertex.
      const selected = partition.cellTriangleIndices.flatMap((indices) => [
        ...indices,
      ]);
      check(
        selected.length === partition.cells.length / 3,
        `sub${subdivisions}: cell triangle indices cover every render triangle`,
      );
      check(
        new Set(selected).size === selected.length,
        `sub${subdivisions}: no render triangle is claimed by two cells`,
      );
      for (let cell = 0; cell < partition.cellCount; cell++) {
        const own = directionKey(partition.positions, cell);
        for (const triangle of partition.cellTriangleIndices[cell]) {
          const corners = [0, 1, 2].map((k) =>
            directionKey(partition.positions, partition.cells[triangle * 3 + k]),
          );
          check(
            corners.includes(own),
            `sub${subdivisions}: cell ${cell} selection only holds its own triangles`,
          );
        }
      }

      // Outline loop per cell: closed chain of alternating edge midpoints and
      // face centers, never crossing through another cell's vertex.
      check(
        partition.cellBoundaries.length === partition.cellCount,
        `sub${subdivisions}: one cyclic boundary per cell`,
      );
      check(
        partition.cellBoundaries.every(
          (loop) =>
            loop.length >= 6 &&
            loop.length % 2 === 0 &&
            loop.every((vertex) => vertex >= partition.cellCount),
        ),
        `sub${subdivisions}: boundaries chain welded midpoints and face centers`,
      );
    }
  },

  // Longitude-seam and pole splitting across subdivision levels.
  seam(check) {
    for (const subdivisions of SUBDIVISIONS) {
      const partition = icosphereCells({radius: 1, subdivisions});
      const S = subdivisions + 1;

      // Splitting only duplicates render vertices; triangle count is untouched.
      const primalTriangles = 20 * (subdivisions + 1) ** 2;
      check(
        partition.cells.length / 3 === primalTriangles * 6,
        `sub${subdivisions}: three quads times two triangles per primal triangle`,
      );
      // Welded mesh = cells + one midpoint per primal edge + one center per
      // primal triangle; seam/pole splitting must grow the render array beyond it.
      const weldedVertices =
        partition.cellCount + 30 * S * S + 20 * S * S;
      check(
        partition.positions.length / 3 > weldedVertices,
        `sub${subdivisions}: seam/pole splitting introduces render duplicates`,
      );

      // No render triangle interpolates across the texture wrap.
      let crossing = 0;
      for (let t = 0; t < partition.cells.length; t += 3) {
        const us = [0, 1, 2].map(
          (k) => partition.uvs[partition.cells[t + k] * 2],
        );
        if (Math.max(...us) - Math.min(...us) > 0.5) crossing++;
      }
      check(crossing === 0, `sub${subdivisions}: no triangle crosses the longitude seam`);

      // A cell straddling the seam keeps one identity but owns render vertices
      // at more than one longitude value.
      const seamCell = partition.cellBoundaries
        .map((_, cell) => cell)
        .find((cell) => {
          const u = partition.uvs[cell * 2];
          return u < 0.05 || u > 0.95;
        });
      check(seamCell !== undefined, `sub${subdivisions}: a seam-straddling cell exists`);
      if (seamCell !== undefined) {
        const own = directionKey(partition.positions, seamCell);
        const longitudes = new Set();
        for (let i = 0; i < partition.positions.length / 3; i++) {
          if (directionKey(partition.positions, i) === own) {
            longitudes.add(Math.round(partition.uvs[i * 2] * 1e6));
          }
        }
        check(
          longitudes.size > 1,
          `sub${subdivisions}: seam cell is split into multiple uvs but stays one cell`,
        );
        check(
          [...partition.cellTriangleIndices[seamCell]].every((triangle) => {
            const us = [0, 1, 2].map(
              (k) => partition.uvs[partition.cells[triangle * 3 + k] * 2],
            );
            return Math.max(...us) - Math.min(...us) <= 0.5;
          }),
          `sub${subdivisions}: seam cell triangles stay inside one texture window`,
        );
      }

      // A pole cell only exists when a subdivision sample lands exactly on a
      // pole (even S: odd subdivision levels). When present it is duplicated
      // per touching triangle rather than keeping one undefined longitude.
      const poleCell = Array.from(
        {length: partition.cellCount},
        (_, cell) => cell,
      ).find((cell) => Math.abs(partition.normals[cell * 3 + 1]) > 1 - 1e-4);
      if (poleCell !== undefined) {
        const own = directionKey(partition.positions, poleCell);
        let duplicates = 0;
        for (let i = 0; i < partition.positions.length / 3; i++) {
          if (directionKey(partition.positions, i) === own) duplicates++;
        }
        check(duplicates > 1, `sub${subdivisions}: pole vertex is split per triangle`);
      }
    }

    // Deterministic pole handling on a seed whose vertices sit exactly on the
    // geographic poles: the pole cell stays one identity with one render
    // duplicate per incident triangle and a longitude midway between the
    // triangle's other corners.
    const polar = utils.computeSphericalCells(octahedronPolygons({radius: 1}), {
      radius: 1,
      subdivisions: 0,
    });
    const polarPoleCells = Array.from(
      {length: polar.cellCount},
      (_, cell) => cell,
    ).filter((cell) => Math.abs(polar.normals[cell * 3 + 1]) > 1 - 1e-6);
    check(polarPoleCells.length === 2, "octahedral seed exposes two pole cells");
    for (const cell of polarPoleCells) {
      const own = directionKey(polar.positions, cell);
      const longitudes = new Set();
      let duplicates = 0;
      for (let i = 0; i < polar.positions.length / 3; i++) {
        if (directionKey(polar.positions, i) === own) {
          duplicates++;
          longitudes.add(Math.round(polar.uvs[i * 2] * 1e6));
        }
      }
      check(duplicates > 1, "pole cell is split across its incident triangles");
      check(longitudes.size === duplicates, "each pole duplicate gets its own longitude");
      check(
        Math.abs(
          polar.cellAreas.reduce((sum, area) => sum + area, 0) - TAU * 2,
        ) < 1e-9,
        "pole splitting preserves the 4*pi total area",
      );
    }
  },

  // The old icosphere options and arrays are unchanged, and the cell builder
  // reuses its radius and projection sampling.
  compatibility(check) {
    const legacy = icosphere({radius: 2, subdivisions: 1});
    check(legacy.positions.length / 3 === 59, "legacy icosphere vertex count");
    check(legacy.cells.length / 3 === 80, "legacy icosphere triangle count");
    check(legacy.uvs.length / 2 === 59, "legacy icosphere uv count");
    check(
      legacy.positions.length === legacy.normals.length,
      "legacy icosphere normals match positions",
    );

    for (const subdivisions of SUBDIVISIONS) {
      for (const projection of [undefined, "gnomonic", "spherical"]) {
        const options = {radius: 1.5, subdivisions};
        if (projection) options.projection = projection;

        const mesh = icosphere(options);
        const partition = icosphereCells(options);

        // Same radius, same sampled directions before seam splitting.
        const cellDirections = directionSet(
          partition.positions.subarray(0, partition.cellCount * 3),
        );
        const meshDirections = directionSet(
          mesh.positions.subarray(0, partition.cellCount * 3),
        );
        let missing = 0;
        for (const key of cellDirections) if (!meshDirections.has(key)) missing++;
        check(
          missing === 0,
          `sub${subdivisions} ${projection ?? "default"}: cell sampling matches icosphere`,
        );

        let radiusError = 0;
        for (let i = 0; i < partition.positions.length / 3; i++) {
          radiusError = Math.max(
            radiusError,
            Math.abs(
              Math.hypot(
                partition.positions[i * 3],
                partition.positions[i * 3 + 1],
                partition.positions[i * 3 + 2],
              ) - 1.5,
            ),
          );
        }
        check(radiusError < 1e-5, "cell mesh keeps the configured sphere radius");

        // Same array contract as a SimplicialComplex.
        check(
          partition.positions instanceof Float32Array &&
            partition.normals instanceof Float32Array &&
            partition.uvs instanceof Float32Array &&
            partition.cells.length % 3 === 0,
          "cell mesh exposes renderable typed arrays",
        );
        check(
          [...partition.cells].every((index) => index < partition.positions.length / 3),
          "cell indices stay inside the split vertex array",
        );
      }
    }
  },
};
