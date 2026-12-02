#!/usr/bin/env node
/**
 * example/contour-index.js
 *
 * Builds a small "two blobs meeting at a saddle" branch field, builds a
 * contour index once, and uses the contour tree to pick the two branch
 * surfaces that exist below the merge event.  The selected meshes are
 * written as an OBJ file with one `g arc_<id>` group per tree arc.
 *
 * Usage:
 *   node example/contour-index.js [output.obj]
 *
 * With no argument the file is written next to this script as
 * components.obj.  Only Node.js built-in modules are used.
 */
"use strict";

const fs = require("fs");
const path = require("path");
const { createContourIndex } = require("../index.js");

const outPath = process.argv[2] || path.join(__dirname, "components.obj");

// ---- Branch field: two low lobes on a 5x4x4 grid, rank-spaced so every
// sample value is finite and pairwise distinct with unit gaps.  The score
// is the distance to the nearer of two lobe centres plus a gentle tilt that
// breaks symmetry without moving the two-blob merge topology.
const dims = [5, 4, 4];
const nx = dims[0], ny = dims[1];
function coordOf(id) {
  return [id % nx, Math.floor(id / nx) % ny, Math.floor(id / (nx * ny))];
}
const cy = (dims[1] - 1) / 2;
const cz = (dims[2] - 1) / 2;
const scoreOf = (id) => {
  const [x, y, z] = coordOf(id);
  const d1 = (x - 1) ** 2 + (y - cy) ** 2 + (z - cz) ** 2;
  const d2 = (x - (dims[0] - 2)) ** 2 + (y - cy) ** 2 + (z - cz) ** 2;
  return Math.min(d1, d2) + 0.9 * x + 0.31 * y + 0.17 * z;
};
const sampleCount = dims[0] * dims[1] * dims[2];
const order = Array.from({ length: sampleCount }, (_, i) => i)
  .sort((a, b) => scoreOf(a) - scoreOf(b) || a - b);
const values = new Float64Array(sampleCount);
order.forEach((id, rank) => { values[id] = rank; });

// ---- Build the index and locate the saddle where the two branches merge.
const index = createContourIndex(dims, values, [[0, 0, 0], dims]);
const tree = index.tree();

let mergeNode = null;
let branchArcs = null;
for (const node of tree.nodes) {
  const incoming = tree.arcs.filter((a) => a.high === node.id);
  const lower = incoming.filter((a) => values[a.low] < values[node.id]);
  if (lower.length === 2 && incoming.length === 2) {
    mergeNode = node;
    branchArcs = lower;
    break;
  }
}
if (!mergeNode || !branchArcs) {
  throw new Error("example: could not find the two-branch merge node in the contour tree");
}

// Pick a rule level just below the saddle where both branch arcs are active.
const lowestHigh = Math.max(...branchArcs.map((a) => values[a.low]));
const level = (lowestHigh + values[mergeNode.id]) * 0.5;
if (!Number.isFinite(level) || values.includes(level)) {
  throw new Error("example: selected level must be finite and non-critical");
}

// ---- Extract one mesh per selected arc and serialize grouped OBJ.
const lines = [];
lines.push("# Contour index branch-selection example");
lines.push("# dims=" + JSON.stringify(dims) + " level=" + level.toFixed(3));
lines.push("# mergeNode=" + mergeNode.id + " (value " + values[mergeNode.id] + ")");
lines.push("# selected arcs=" + branchArcs.map((a) => a.id).join(","));
let vertexOffset = 0;
let totalV = 0;
let totalF = 0;

for (const arc of branchArcs) {
  const mesh = index.slice(level, [arc.id]);
  if (mesh.cells.length === 0 || mesh.positions.length === 0) {
    throw new Error("example: arc " + arc.id + " produced an empty mesh at level " + level);
  }
  lines.push("");
  lines.push("g arc_" + arc.id);
  lines.push("o branch_arc_" + arc.id + "_low" + arc.low + "_high" + arc.high);
  for (const p of mesh.positions) {
    lines.push("v " + p[0].toFixed(6) + " " + p[1].toFixed(6) + " " + p[2].toFixed(6));
  }
  for (const cell of mesh.cells) {
    lines.push("f " + cell.map((vi) => vertexOffset + vi + 1).join(" "));
  }
  vertexOffset += mesh.positions.length;
  totalV += mesh.positions.length;
  totalF += mesh.cells.length;
  const stats = index.stats();
  console.log("arc " + arc.id + " (node " + arc.low + " -> " + arc.high + "): " +
    mesh.positions.length + " vertices, " + mesh.cells.length + " faces, " +
    stats.queryTetrahedra + " tetrahedra read");
}

fs.mkdirSync(path.dirname(outPath), { recursive: true });
fs.writeFileSync(outPath, lines.join("\n") + "\n", "utf8");
console.log("wrote " + outPath + " (" + totalV + " vertices, " + totalF + " faces, " +
  branchArcs.length + " arc groups)");

// Also print the tree summary for interactive exploration.
console.log("contour tree: " + tree.nodes.length + " nodes, " + tree.arcs.length + " arcs");
const s = index.stats();
console.log("build scale: " + s.sampleCount + " samples, " + s.tetrahedronCount + " tetrahedra");
