import {icosphereCells} from "../index.js";

// Readable summary of the sphere partition on a small icosphere: one row per
// cell with its unit-sphere area (solid angle), share of the sphere, render
// triangle count and neighbor cells, plus cross-checks against 4*pi and the
// neighbor pairs reached from both sides.
const SUBDIVISIONS = 0;
const partition = icosphereCells({radius: 1, subdivisions: SUBDIVISIONS});
const totalArea = partition.cellAreas.reduce((sum, area) => sum + area, 0);

console.log(
  `icosphereCells subdivisions=${SUBDIVISIONS} cells=${partition.cellCount} ` +
    `renderVertices=${partition.positions.length / 3} triangles=${partition.cells.length / 3}`,
);
console.log(
  "cell |  solid angle  | share of sphere | triangles | neighbors",
);
console.log("-".repeat(64));
for (let cell = 0; cell < partition.cellCount; cell++) {
  const area = partition.cellAreas[cell];
  const triangles = partition.cellTriangleIndices[cell].length;
  const neighbors = partition.cellNeighbors[cell].join(",");
  console.log(
    `${String(cell).padStart(4)} | ${area.toFixed(8)} | ${(
      (area / totalArea) *
      100
    )
      .toFixed(3)
      .padStart(7)}%       | ${String(triangles).padStart(9)} | ${neighbors}`,
  );
}

const pairCount =
  partition.cellNeighbors.reduce((sum, neighbors) => sum + neighbors.length, 0) / 2;
let symmetric = 0;
for (let cell = 0; cell < partition.cellCount; cell++) {
  for (const neighbor of partition.cellNeighbors[cell]) {
    if (partition.cellNeighbors[neighbor].includes(cell)) symmetric++;
  }
}

console.log("-".repeat(64));
console.log(
  `total solid angle: ${totalArea.toFixed(12)} vs 4*pi=${(4 * Math.PI).toFixed(12)} ` +
    `(error ${Math.abs(totalArea - 4 * Math.PI).toExponential(2)})`,
);
console.log(
  `common edges: ${pairCount} undirected, ${symmetric} neighbor links reached from both sides`,
);
