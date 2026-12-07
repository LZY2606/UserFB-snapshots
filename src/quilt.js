"use strict";

/**
 * quilt.js - example-based texture synthesis
 *
 * Rectangular patches are picked from a small source image and stitched
 * into a larger texture. Patch candidates are ranked by the RGB squared
 * error over the already filled pixels, one global binary min-cut (graph
 * cuts / max-flow) decides per pixel whether the old output pixel or the
 * incoming patch pixel survives. Overlaps are solved jointly: there is one
 * graph for the whole patch, no per-seam union and no color averaging.
 *
 * CommonJS only, Node built-in modules only.
 */

const U32_MOD = 4294967296; // 2^32
const LCG_MUL = 1664525;
const LCG_INC = 1013904223;

function isInteger(value) {
  return typeof value === "number" && Number.isInteger(value);
}

function isArrayLike(value) {
  return (
    (Array.isArray(value) ||
      (ArrayBuffer.isView(value) && !(value instanceof DataView))) &&
    value !== null
  );
}

function validateImage(image, name, minSide, maxSide) {
  if (image === null || typeof image !== "object") {
    throw new TypeError(name + " must be an object");
  }

  if (!isInteger(image.width) || image.width < minSide || image.width > maxSide) {
    throw new RangeError(
      name + ".width must be an integer in [" + minSide + "," + maxSide + "]"
    );
  }

  if (
    !isInteger(image.height) ||
    image.height < minSide ||
    image.height > maxSide
  ) {
    throw new RangeError(
      name + ".height must be an integer in [" + minSide + "," + maxSide + "]"
    );
  }

  if (!isArrayLike(image.data)) {
    throw new TypeError(name + ".data must be an array or a TypedArray");
  }

  const length = image.width * image.height * 4;

  if (image.data.length !== length) {
    throw new RangeError(
      name + ".data length must be " + length + " for the given dimensions"
    );
  }

  for (let i = 0; i < length; i++) {
    const value = image.data[i];

    if (!isInteger(value) || value < 0 || value > 255) {
      throw new RangeError(
        name + ".data components must be integers in [0,255]"
      );
    }
  }
}

function validateOptions(options, source) {
  if (options === null || typeof options !== "object") {
    throw new TypeError("options must be an object");
  }

  if (
    !isInteger(options.width) ||
    options.width < 6 ||
    options.width > 128
  ) {
    throw new RangeError("options.width must be an integer in [6,128]");
  }

  if (
    !isInteger(options.height) ||
    options.height < 6 ||
    options.height > 128
  ) {
    throw new RangeError("options.height must be an integer in [6,128]");
  }

  if (
    !isInteger(options.patchWidth) ||
    options.patchWidth < 3 ||
    options.patchWidth > source.width ||
    options.patchWidth >= options.width
  ) {
    throw new RangeError(
      "options.patchWidth must be an integer in [3, source.width] and strictly smaller than options.width"
    );
  }

  if (
    !isInteger(options.patchHeight) ||
    options.patchHeight < 3 ||
    options.patchHeight > source.height ||
    options.patchHeight >= options.height
  ) {
    throw new RangeError(
      "options.patchHeight must be an integer in [3, source.height] and strictly smaller than options.height"
    );
  }

  if (
    !isInteger(options.overlapX) ||
    options.overlapX < 1 ||
    options.overlapX > options.patchWidth - 1
  ) {
    throw new RangeError(
      "options.overlapX must be an integer in [1, patchWidth-1]"
    );
  }

  if (
    !isInteger(options.overlapY) ||
    options.overlapY < 1 ||
    options.overlapY > options.patchHeight - 1
  ) {
    throw new RangeError(
      "options.overlapY must be an integer in [1, patchHeight-1]"
    );
  }

  if (
    typeof options.tolerance !== "number" ||
    !Number.isFinite(options.tolerance) ||
    options.tolerance < 0
  ) {
    throw new RangeError("options.tolerance must be a finite non-negative number");
  }

  if (
    !isInteger(options.seed) ||
    options.seed < 0 ||
    options.seed > U32_MOD - 1
  ) {
    throw new RangeError("options.seed must be a uint32 integer");
  }

  if (typeof options.wrap !== "boolean") {
    throw new TypeError("options.wrap must be a boolean");
  }
}

/**
 * Dinic's max-flow on the s-t graph of the two-label problem.
 *
 * Nodes 0..n-1 are the cells, n is the old-label terminal (source),
 * n+1 the new-label terminal (sink). Edges arrive as [from, to, capacity].
 * Returns the reachable set from the source in the residual graph.
 */
function maxFlowReachable(nodeCount, source, sink, edges) {
  const graph = new Array(nodeCount);

  for (let i = 0; i < nodeCount; i++) {
    graph[i] = [];
  }

  // Terminal constraints arrive as Infinity; resolve them to a capacity
  // larger than every finite cut combined, so the flow value stays an
  // exact integer while no finite cut can cross a terminal edge.
  let finiteTotal = 0;

  for (const edge of edges) {
    if (edge[2] !== Infinity) {
      finiteTotal += edge[2];
    }
  }

  const infinite = finiteTotal + 1;

  function addEdge(from, to, capacity) {
    graph[from].push({
      to: to,
      rev: graph[to].length,
      cap: capacity === Infinity ? infinite : capacity,
    });
    graph[to].push({
      to: from,
      rev: graph[from].length - 1,
      cap: 0,
    });
  }

  for (const edge of edges) {
    addEdge(edge[0], edge[1], edge[2]);
  }

  const level = new Int32Array(nodeCount);
  const cursor = new Int32Array(nodeCount);
  const queue = new Int32Array(nodeCount);

  function bfs() {
    level.fill(-1);
    level[source] = 0;

    let head = 0;
    let tail = 0;
    queue[tail++] = source;

    while (head < tail) {
      const u = queue[head++];

      for (const edge of graph[u]) {
        if (edge.cap > 0 && level[edge.to] < 0) {
          level[edge.to] = level[u] + 1;
          queue[tail++] = edge.to;
        }
      }
    }

    return level[sink] >= 0;
  }

  function dfs(u, pushed) {
    if (u === sink) {
      return pushed;
    }

    for (let i = cursor[u]; i < graph[u].length; i++) {
      cursor[u] = i;
      const edge = graph[u][i];

      if (edge.cap > 0 && level[edge.to] === level[u] + 1) {
        const flow = dfs(edge.to, Math.min(pushed, edge.cap));

        if (flow > 0) {
          edge.cap -= flow;
          graph[edge.to][edge.rev].cap += flow;
          return flow;
        }
      }
    }

    return 0;
  }

  let flow = 0;

  while (bfs()) {
    cursor.fill(0);

    while (true) {
      const pushed = dfs(source, infinite);

      if (pushed === 0) {
        break;
      }

      flow += pushed;
    }
  }

  const reachable = new Uint8Array(nodeCount);
  let head = 0;
  let tail = 0;
  queue[tail++] = source;
  reachable[source] = 1;

  while (head < tail) {
    const u = queue[head++];

    for (const edge of graph[u]) {
      if (edge.cap > 0 && !reachable[edge.to]) {
        reachable[edge.to] = 1;
        queue[tail++] = edge.to;
      }
    }
  }

  return { reachable: reachable, flow: flow };
}

/**
 * Global minimum of the two-label energy described by problem:
 *
 * { width, height, oldRGBA, newRGBA, filled, forceOld, forceNew }
 *
 * Label 0 keeps the old pixel, label 1 takes the new one. Unfilled cells
 * are forced to 1. The energy sums d[p]+d[q] over four-neighbour edges
 * whose endpoints get different labels, d being the RGB squared difference
 * on filled cells and 0 on unfilled ones (alpha never participates).
 */
function cut(problem) {
  if (problem === null || typeof problem !== "object") {
    throw new TypeError("problem must be an object");
  }

  const width = problem.width;
  const height = problem.height;

  if (!isInteger(width) || width < 1 || !isInteger(height) || height < 1) {
    throw new RangeError("problem.width/height must be positive integers");
  }

  const cells = width * height;
  const rgbaLength = cells * 4;

  if (!isArrayLike(problem.oldRGBA) || problem.oldRGBA.length !== rgbaLength) {
    throw new RangeError("problem.oldRGBA length must be width*height*4");
  }

  if (!isArrayLike(problem.newRGBA) || problem.newRGBA.length !== rgbaLength) {
    throw new RangeError("problem.newRGBA length must be width*height*4");
  }

  if (!isArrayLike(problem.filled) || problem.filled.length !== cells) {
    throw new RangeError("problem.filled length must be width*height");
  }

  const forceOld = problem.forceOld || new Uint8Array(cells);
  const forceNew = problem.forceNew || new Uint8Array(cells);

  if (!isArrayLike(forceOld) || forceOld.length !== cells) {
    throw new RangeError("problem.forceOld length must be width*height");
  }

  if (!isArrayLike(forceNew) || forceNew.length !== cells) {
    throw new RangeError("problem.forceNew length must be width*height");
  }

  for (let i = 0; i < rgbaLength; i++) {
    if (
      typeof problem.oldRGBA[i] !== "number" ||
      !Number.isFinite(problem.oldRGBA[i])
    ) {
      throw new RangeError("problem.oldRGBA must contain finite numbers");
    }

    if (
      typeof problem.newRGBA[i] !== "number" ||
      !Number.isFinite(problem.newRGBA[i])
    ) {
      throw new RangeError("problem.newRGBA must contain finite numbers");
    }
  }

  const d = new Float64Array(cells);

  for (let i = 0; i < cells; i++) {
    const isFilled = problem.filled[i] === 1 || problem.filled[i] === true;
    const forcedOld = forceOld[i] === 1 || forceOld[i] === true;
    const forcedNew = forceNew[i] === 1 || forceNew[i] === true;

    if (forcedOld && forcedNew) {
      throw new RangeError("cell " + i + " is forced to both labels");
    }

    if (!isFilled && forcedOld) {
      throw new RangeError("unfilled cell " + i + " cannot be forced old");
    }

    if (isFilled) {
      const offset = i * 4;
      const dr = problem.oldRGBA[offset] - problem.newRGBA[offset];
      const dg = problem.oldRGBA[offset + 1] - problem.newRGBA[offset + 1];
      const db = problem.oldRGBA[offset + 2] - problem.newRGBA[offset + 2];

      d[i] = dr * dr + dg * dg + db * db;
    }
  }

  const source = cells;
  const sink = cells + 1;
  const edges = [];

  // Undirected neighbour edges, modelled as two directed capacities.
  for (let y = 0; y < height; y++) {
    for (let x = 0; x < width; x++) {
      const p = y * width + x;

      if (x + 1 < width) {
        const q = p + 1;
        const capacity = d[p] + d[q];
        edges.push([p, q, capacity]);
        edges.push([q, p, capacity]);
      }

      if (y + 1 < height) {
        const q = p + width;
        const capacity = d[p] + d[q];
        edges.push([p, q, capacity]);
        edges.push([q, p, capacity]);
      }
    }
  }

  // Terminal constraints. Infinity is resolved to a dominating finite
  // capacity inside the flow solver.
  for (let i = 0; i < cells; i++) {
    const isFilled = problem.filled[i] === 1 || problem.filled[i] === true;
    const forcedOld = forceOld[i] === 1 || forceOld[i] === true;
    const forcedNew = forceNew[i] === 1 || forceNew[i] === true;

    if (forcedOld) {
      edges.push([source, i, Infinity]);
    } else if (forcedNew || !isFilled) {
      edges.push([i, sink, Infinity]);
    }
  }

  const result = maxFlowReachable(cells + 2, source, sink, edges);
  const labels = new Uint8Array(cells);

  for (let i = 0; i < cells; i++) {
    labels[i] = result.reachable[i] ? 0 : 1;

    const forcedOld = forceOld[i] === 1 || forceOld[i] === true;
    const forcedNew = forceNew[i] === 1 || forceNew[i] === true;

    if (forcedOld && labels[i] !== 0) {
      throw new RangeError("internal error: forceOld terminal violated");
    }

    if ((forcedNew || !(problem.filled[i] === 1 || problem.filled[i] === true)) && labels[i] !== 1) {
      throw new RangeError("internal error: forceNew terminal violated");
    }
  }

  return {
    labels: labels,
    energy: result.flow,
  };
}

function rgbSquaredError(dataA, offsetA, dataB, offsetB) {
  const dr = dataA[offsetA] - dataB[offsetB];
  const dg = dataA[offsetA + 1] - dataB[offsetB + 1];
  const db = dataA[offsetA + 2] - dataB[offsetB + 2];

  return dr * dr + dg * dg + db * db;
}

/**
 * Synthesize a width*height texture from a small RGBA source image.
 * Returns { width, height, data, provenance, placements } where data is a
 * Uint8ClampedArray and provenance an Int32Array of source row-major
 * pixel indices. The inputs are never mutated.
 */
function synthesize(source, options) {
  validateImage(source, "source", 2, 64);
  validateOptions(options, source);

  const outWidth = options.width;
  const outHeight = options.height;
  const patchWidth = options.patchWidth;
  const patchHeight = options.patchHeight;
  const wrap = options.wrap;

  const sourceWidth = source.width;
  const sourceHeight = source.height;
  const sourceData = source.data;

  const outSize = outWidth * outHeight;
  const outData = new Uint8ClampedArray(outSize * 4);
  const provenance = new Int32Array(outSize).fill(-1);
  const filled = new Uint8Array(outSize);
  const placements = [];

  let state = options.seed >>> 0;

  const stepX = patchWidth - options.overlapX;
  const stepY = patchHeight - options.overlapY;

  const maxSourceX = sourceWidth - patchWidth;
  const maxSourceY = sourceHeight - patchHeight;

  // Row-major anchor walk: y outer, x inner.
  for (let anchorY = 0; anchorY < outHeight; anchorY += stepY) {
    for (let anchorX = 0; anchorX < outWidth; anchorX += stepX) {
      const blockWidth = wrap
        ? patchWidth
        : Math.min(patchWidth, outWidth - anchorX);
      const blockHeight = wrap
        ? patchHeight
        : Math.min(patchHeight, outHeight - anchorY);

      const localCells = blockWidth * blockHeight;

      const mapOutput = function (localX, localY) {
        const x = wrap
          ? (anchorX + localX) % outWidth
          : anchorX + localX;
        const y = wrap
          ? (anchorY + localY) % outHeight
          : anchorY + localY;

        return y * outWidth + x;
      };

      const isCovered = function (x, y) {
        if (!wrap) {
          return (
            x >= anchorX &&
            x < anchorX + blockWidth &&
            y >= anchorY &&
            y < anchorY + blockHeight
          );
        }

        const localX = (x - anchorX + outWidth) % outWidth;

        if (localX >= blockWidth) {
          return false;
        }

        const localY = (y - anchorY + outHeight) % outHeight;

        return localY < blockHeight;
      };

      // Every source position that fits the full patch is a candidate.
      // Errors count each real filled output cell exactly once: overlap
      // corners are single cells, unfilled cells are skipped, never black.
      const candidateCountTotal =
        (maxSourceX + 1) * (maxSourceY + 1);
      const errors = new Float64Array(candidateCountTotal);
      let minError = Infinity;
      let candidateIndex = 0;
      let allFilled = true;

      for (let localY = 0; localY < blockHeight; localY++) {
        for (let localX = 0; localX < blockWidth; localX++) {
          const outputIndex = mapOutput(localX, localY);

          if (!filled[outputIndex]) {
            allFilled = false;
          }
        }
      }

      for (let sourceY = 0; sourceY <= maxSourceY; sourceY++) {
        for (let sourceX = 0; sourceX <= maxSourceX; sourceX++) {
          let error = 0;

          for (let localY = 0; localY < blockHeight; localY++) {
            for (let localX = 0; localX < blockWidth; localX++) {
              const outputIndex = mapOutput(localX, localY);

              if (filled[outputIndex]) {
                const sourceOffset =
                  ((sourceY + localY) * sourceWidth + (sourceX + localX)) * 4;
                error += rgbSquaredError(
                  outData,
                  outputIndex * 4,
                  sourceData,
                  sourceOffset
                );
              }
            }
          }

          errors[candidateIndex++] = error;

          if (error < minError) {
            minError = error;
          }
        }
      }

      // minError 0 keeps only exact matches, tolerance cannot widen that.
      const threshold =
        minError === 0 ? 0 : minError * (1 + options.tolerance);
      const pool = [];

      candidateIndex = 0;

      for (let sourceY = 0; sourceY <= maxSourceY; sourceY++) {
        for (let sourceX = 0; sourceX <= maxSourceX; sourceX++) {
          if (errors[candidateIndex] <= threshold) {
            pool.push({
              sourceX: sourceX,
              sourceY: sourceY,
              error: errors[candidateIndex],
            });
          }

          candidateIndex++;
        }
      }

      // Exactly one LCG step per placed block, first block included.
      state = (Math.imul(LCG_MUL, state) + LCG_INC) >>> 0;

      const chosen =
        pool[Math.floor((state / U32_MOD) * pool.length)];

      const localFilled = new Uint8Array(localCells);
      const forceOld = new Uint8Array(localCells);
      const forceNew = new Uint8Array(localCells);
      const oldRGBA = new Uint8ClampedArray(localCells * 4);
      const newRGBA = new Uint8ClampedArray(localCells * 4);

      for (let localY = 0; localY < blockHeight; localY++) {
        for (let localX = 0; localX < blockWidth; localX++) {
          const localIndex = localY * blockWidth + localX;
          const outputIndex = mapOutput(localX, localY);
          const sourceOffset =
            ((chosen.sourceY + localY) * sourceWidth +
              (chosen.sourceX + localX)) *
            4;

          newRGBA[localIndex * 4] = sourceData[sourceOffset];
          newRGBA[localIndex * 4 + 1] = sourceData[sourceOffset + 1];
          newRGBA[localIndex * 4 + 2] = sourceData[sourceOffset + 2];
          newRGBA[localIndex * 4 + 3] = sourceData[sourceOffset + 3];

          if (filled[outputIndex]) {
            localFilled[localIndex] = 1;
            oldRGBA[localIndex * 4] = outData[outputIndex * 4];
            oldRGBA[localIndex * 4 + 1] = outData[outputIndex * 4 + 1];
            oldRGBA[localIndex * 4 + 2] = outData[outputIndex * 4 + 2];
            oldRGBA[localIndex * 4 + 3] = outData[outputIndex * 4 + 3];

            const outputX = wrap
              ? (anchorX + localX) % outWidth
              : anchorX + localX;
            const outputY = wrap
              ? (anchorY + localY) % outHeight
              : anchorY + localY;

            const neighbours = [
              [outputX - 1, outputY],
              [outputX + 1, outputY],
              [outputX, outputY - 1],
              [outputX, outputY + 1],
            ];

            for (const neighbour of neighbours) {
              let nx = neighbour[0];
              let ny = neighbour[1];

              if (wrap) {
                nx = (nx + outWidth) % outWidth;
                ny = (ny + outHeight) % outHeight;
              } else if (nx < 0 || nx >= outWidth || ny < 0 || ny >= outHeight) {
                continue;
              }

              const neighbourIndex = ny * outWidth + nx;

              if (filled[neighbourIndex] && !isCovered(nx, ny)) {
                forceOld[localIndex] = 1;
                break;
              }
            }
          } else {
            forceNew[localIndex] = 1;
          }
        }
      }

      const centerIndex =
        Math.floor(blockHeight / 2) * blockWidth +
        Math.floor(blockWidth / 2);

      let skipped = false;
      let labels;
      let energy = 0;

      if (allFilled) {
        if (forceOld[centerIndex]) {
          skipped = true;
        } else {
          forceNew[centerIndex] = 1;
        }
      }

      if (skipped) {
        labels = new Uint8Array(localCells);
      } else {
        const result = cut({
          width: blockWidth,
          height: blockHeight,
          oldRGBA: oldRGBA,
          newRGBA: newRGBA,
          filled: localFilled,
          forceOld: forceOld,
          forceNew: forceNew,
        });

        labels = result.labels;
        energy = result.energy;

        for (let localY = 0; localY < blockHeight; localY++) {
          for (let localX = 0; localX < blockWidth; localX++) {
            const localIndex = localY * blockWidth + localX;

            if (labels[localIndex] === 1) {
              const outputIndex = mapOutput(localX, localY);
              const sourcePixelIndex =
                (chosen.sourceY + localY) * sourceWidth +
                (chosen.sourceX + localX);
              const sourceOffset = sourcePixelIndex * 4;

              outData[outputIndex * 4] = sourceData[sourceOffset];
              outData[outputIndex * 4 + 1] = sourceData[sourceOffset + 1];
              outData[outputIndex * 4 + 2] = sourceData[sourceOffset + 2];
              outData[outputIndex * 4 + 3] = sourceData[sourceOffset + 3];
              provenance[outputIndex] = sourcePixelIndex;
              filled[outputIndex] = 1;
            }
          }
        }
      }

      placements.push({
        x: anchorX,
        y: anchorY,
        sourceX: chosen.sourceX,
        sourceY: chosen.sourceY,
        candidateCount: pool.length,
        score: chosen.error,
        energy: energy,
        skipped: skipped,
        labels: labels,
      });
    }
  }

  return {
    width: outWidth,
    height: outHeight,
    data: outData,
    provenance: provenance,
    placements: placements,
  };
}

function plugin(tgen) {
  tgen.cut = cut;
  tgen.quilt = synthesize;

  // No seed/rgba/blend defaults: the quilt LCG owns the randomness and the
  // result replaces the texture without any blend.
  tgen.effect("quilt", {}, function ($g, params) {
    if (params === null || typeof params !== "object") {
      throw new TypeError("quilt params must be { source, options }");
    }

    const options = Object.assign({}, params.options, {
      width: $g.texture.width,
      height: $g.texture.height,
    });

    const result = synthesize(params.source, options);

    // Replace, never blend: whole RGBA groups already come from one pixel.
    $g.texture.data = result.data;

    // JSON-safe stored params: TypedArray source data becomes a plain array,
    // cut state and synthesis result are not persisted. The original source
    // object and its data stay untouched.
    params.source = {
      width: params.source.width,
      height: params.source.height,
      data: Array.from(params.source.data),
    };
    params.options = Object.assign({}, options);

    return params;
  });

  // doEffect() always advances calc.seed (randomseed plus the generic
  // count/level/opacity checks) before the effect function runs. Wrap it so
  // a quilt call leaves calc.seed exactly as it was before the call.
  const getGenerator = tgen.getGenerator;

  tgen.getGenerator = function () {
    const generator = getGenerator.apply(this, arguments);
    const doEffect = generator.doEffect;

    generator.doEffect = function (name) {
      const seedBefore = generator.calc.seed;
      const result = doEffect.apply(generator, arguments);

      if (name === "quilt") {
        generator.calc.seed = seedBefore;
      }

      return result;
    };

    return generator;
  };
}

module.exports = plugin;
module.exports.cut = cut;
module.exports.synthesize = synthesize;
