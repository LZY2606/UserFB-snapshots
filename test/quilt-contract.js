"use strict";

/**
 * Contract tests for src/quilt.js - example-based texture synthesis.
 *
 * Four groups, each receiving the check context from
 * task_support/check.cjs: candidates, cuts, periodic, replay. The groups
 * only assert through c.check() and return normally; the driver prints the
 * completion markers.
 */

const quilt = require("../src/quilt.js");
const tgen = require("../index.js");

const U32_MOD = 4294967296;
const LCG_MUL = 1664525;
const LCG_INC = 1013904223;

function lcgNext(state) {
  return (Math.imul(LCG_MUL, state) + LCG_INC) >>> 0;
}

function makeLcg(seed) {
  let state = seed >>> 0;

  return function () {
    state = lcgNext(state);
    return state / U32_MOD;
  };
}

// Deterministic RGBA source image, row-major, values in [0,255].
function makeSource(width, height, seed) {
  const random = makeLcg(seed);
  const data = new Array(width * height * 4);

  for (let i = 0; i < width * height; i++) {
    data[i * 4] = Math.floor(random() * 256);
    data[i * 4 + 1] = Math.floor(random() * 256);
    data[i * 4 + 2] = Math.floor(random() * 256);
    data[i * 4 + 3] = 255;
  }

  return { width: width, height: height, data: data };
}

function rgbSquared(a, offsetA, b, offsetB) {
  const dr = a[offsetA] - b[offsetB];
  const dg = a[offsetA + 1] - b[offsetB + 1];
  const db = a[offsetA + 2] - b[offsetB + 2];

  return dr * dr + dg * dg + db * db;
}

// Replay the placement bookkeeping independently: candidate enumeration,
// filled-set error sums, pool threshold and LCG pick. Returns the snapshot
// image/provenance rebuilt purely from the recorded placements.
function replaySynthesis(source, options, result, stopIndex) {
  const width = result.width;
  const height = result.height;
  const sourceWidth = source.width;
  const data = new Float64Array(width * height * 4);
  const provenance = new Int32Array(width * height).fill(-1);
  const filled = new Uint8Array(width * height);
  const references = [];
  let state = options.seed >>> 0;

  const blockDims = function (placement) {
    if (options.wrap) {
      return [options.patchWidth, options.patchHeight];
    }

    return [
      Math.min(options.patchWidth, width - placement.x),
      Math.min(options.patchHeight, height - placement.y),
    ];
  };

  const mapOutput = function (placement, blockWidth, localX, localY) {
    const x = options.wrap
      ? (placement.x + localX) % width
      : placement.x + localX;
    const y = options.wrap
      ? (placement.y + localY) % height
      : placement.y + localY;

    return y * width + x;
  };

  for (let placementIndex = 0; placementIndex < result.placements.length; placementIndex++) {
    const placement = result.placements[placementIndex];

    if (stopIndex !== undefined && placementIndex >= stopIndex) {
      break;
    }

    const block = blockDims(placement);
    const blockWidth = block[0];
    const blockHeight = block[1];
    const maxSourceX = sourceWidth - options.patchWidth;
    const maxSourceY = source.height - options.patchHeight;
    const candidates = [];
    let minError = Infinity;
    let allFilled = true;

    for (let localY = 0; localY < blockHeight; localY++) {
      for (let localX = 0; localX < blockWidth; localX++) {
        if (!filled[mapOutput(placement, blockWidth, localX, localY)]) {
          allFilled = false;
        }
      }
    }

    // Candidate order is source y, then source x.
    for (let sourceY = 0; sourceY <= maxSourceY; sourceY++) {
      for (let sourceX = 0; sourceX <= maxSourceX; sourceX++) {
        let error = 0;

        // Every real filled cell counts exactly once: corners are a single
        // cell, unfilled cells are skipped rather than treated as black.
        for (let localY = 0; localY < blockHeight; localY++) {
          for (let localX = 0; localX < blockWidth; localX++) {
            const outputIndex = mapOutput(
              placement,
              blockWidth,
              localX,
              localY
            );

            if (filled[outputIndex]) {
              const sourceOffset =
                ((sourceY + localY) * sourceWidth + (sourceX + localX)) * 4;
              error += rgbSquared(data, outputIndex * 4, source.data, sourceOffset);
            }
          }
        }

        candidates.push({ sourceX: sourceX, sourceY: sourceY, error: error });

        if (error < minError) {
          minError = error;
        }
      }
    }

    // A zero minimum keeps only exact matches, no matter how large the
    // tolerance is.
    const threshold =
      minError === 0 ? 0 : minError * (1 + options.tolerance);
    const pool = candidates.filter(function (candidate) {
      return candidate.error <= threshold;
    });

    state = lcgNext(state);
    const pick = pool[Math.floor((state / U32_MOD) * pool.length)];

    references[placementIndex] = {
      pool: pool,
      pick: pick,
      minError: minError,
      allFilled: allFilled,
      blockWidth: blockWidth,
      blockHeight: blockHeight,
    };

    if (placement.skipped) {
      continue;
    }

    for (let localY = 0; localY < blockHeight; localY++) {
      for (let localX = 0; localX < blockWidth; localX++) {
        const localIndex = localY * blockWidth + localX;

        if (placement.labels[localIndex] !== 1) {
          continue;
        }

        const outputIndex = mapOutput(
          placement,
          blockWidth,
          localX,
          localY
        );
        const sourcePixel =
          (placement.sourceY + localY) * sourceWidth +
          (placement.sourceX + localX);
        const sourceOffset = sourcePixel * 4;

        for (let k = 0; k < 4; k++) {
          data[outputIndex * 4 + k] = source.data[sourceOffset + k];
        }

        provenance[outputIndex] = sourcePixel;
        filled[outputIndex] = 1;
      }
    }
  }

  return {
    data: data,
    provenance: provenance,
    filled: filled,
    references: references,
  };
}

// Exhaustive optimum of a cut problem: every legal labeling of at most 12
// cells, energy over the four-neighbour undirected edges.
function bruteCut(problem) {
  const width = problem.width;
  const height = problem.height;
  const cells = width * height;
  const d = new Float64Array(cells);

  for (let i = 0; i < cells; i++) {
    if (!problem.filled[i]) {
      d[i] = 0;
      continue;
    }

    d[i] = rgbSquared(
      problem.oldRGBA,
      i * 4,
      problem.newRGBA,
      i * 4
    );
  }

  const edges = [];

  for (let y = 0; y < height; y++) {
    for (let x = 0; x < width; x++) {
      const p = y * width + x;

      if (x + 1 < width) {
        edges.push([p, p + 1]);
      }

      if (y + 1 < height) {
        edges.push([p, p + width]);
      }
    }
  }

  function feasible(mask) {
    for (let i = 0; i < cells; i++) {
      const label = (mask >> i) & 1;

      if (!problem.filled[i] && label !== 1) {
        return false;
      }

      if (problem.forceOld && problem.forceOld[i] && label !== 0) {
        return false;
      }

      if (problem.forceNew && problem.forceNew[i] && label !== 1) {
        return false;
      }
    }

    return true;
  }

  function energy(mask) {
    let total = 0;

    for (const edge of edges) {
      if (((mask >> edge[0]) & 1) !== ((mask >> edge[1]) & 1)) {
        total += d[edge[0]] + d[edge[1]];
      }
    }

    return total;
  }

  let best = Infinity;
  let bestMask = 0;

  for (let mask = 0; mask < 1 << cells; mask++) {
    if (!feasible(mask)) {
      continue;
    }

    const value = energy(mask);

    if (value < best) {
      best = value;
      bestMask = mask;
    }
  }

  return { best: best, bestMask: bestMask, energy: energy, d: d };
}

function energyOfLabels(problem, labels) {
  const reference = bruteCut(problem);
  let total = 0;
  const width = problem.width;
  const height = problem.height;

  for (let y = 0; y < height; y++) {
    for (let x = 0; x < width; x++) {
      const p = y * width + x;

      if (x + 1 < width) {
        const q = p + 1;

        if (labels[p] !== labels[q]) {
          total += reference.d[p] + reference.d[q];
        }
      }

      if (y + 1 < height) {
        const q = p + width;

        if (labels[p] !== labels[q]) {
          total += reference.d[p] + reference.d[q];
        }
      }
    }
  }

  return total;
}

// Per-cell greedy (iterated conditional modes): the degenerate "union of
// independent local decisions" approach that a single global cut replaces.
function greedyCut(problem, d) {
  const width = problem.width;
  const height = problem.height;
  const cells = width * height;
  const labels = new Uint8Array(cells);

  for (let i = 0; i < cells; i++) {
    if (!problem.filled[i] || (problem.forceNew && problem.forceNew[i])) {
      labels[i] = 1;
    }
  }

  const neighbours = function (i) {
    const x = i % width;
    const y = (i / width) | 0;
    const out = [];

    if (x > 0) {
      out.push(i - 1);
    }

    if (x < width - 1) {
      out.push(i + 1);
    }

    if (y > 0) {
      out.push(i - width);
    }

    if (y < height - 1) {
      out.push(i + width);
    }

    return out;
  };

  let changed = true;

  while (changed) {
    changed = false;

    for (let i = 0; i < cells; i++) {
      if (
        !problem.filled[i] ||
        (problem.forceOld && problem.forceOld[i]) ||
        (problem.forceNew && problem.forceNew[i])
      ) {
        continue;
      }

      const cost = function (label) {
        return neighbours(i).reduce(function (sum, j) {
          return sum + (label !== labels[j] ? d[i] + d[j] : 0);
        }, 0);
      };

      const costOld = cost(0);
      const costNew = cost(1);

      if (costNew < costOld && labels[i] !== 1) {
        labels[i] = 1;
        changed = true;
      } else if (costOld < costNew && labels[i] !== 0) {
        labels[i] = 0;
        changed = true;
      }
    }
  }

  return labels;
}

function rgbaProblem(width, height, grayscaleOld, grayscaleNew, filled, forceOld, forceNew, alphaPattern) {
  const cells = width * height;
  const oldRGBA = new Array(cells * 4);
  const newRGBA = new Array(cells * 4);

  for (let i = 0; i < cells; i++) {
    oldRGBA[i * 4] = grayscaleOld[i];
    oldRGBA[i * 4 + 1] = grayscaleOld[i];
    oldRGBA[i * 4 + 2] = grayscaleOld[i];
    newRGBA[i * 4] = grayscaleNew[i];
    newRGBA[i * 4 + 1] = grayscaleNew[i];
    newRGBA[i * 4 + 2] = grayscaleNew[i];

    if (alphaPattern === "identical") {
      oldRGBA[i * 4 + 3] = 255;
      newRGBA[i * 4 + 3] = 255;
    } else {
      // Different alphas: they must never enter the energy.
      oldRGBA[i * 4 + 3] = (i * 37) % 256;
      newRGBA[i * 4 + 3] = 255 - ((i * 37) % 256);
    }
  }

  return {
    width: width,
    height: height,
    oldRGBA: oldRGBA,
    newRGBA: newRGBA,
    filled: filled,
    forceOld: forceOld || new Uint8Array(cells),
    forceNew: forceNew || new Uint8Array(cells),
  };
}

const groups = {};

groups.candidates = function (c) {
  const source = makeSource(4, 4, 7);
  const options = {
    width: 8,
    height: 8,
    patchWidth: 3,
    patchHeight: 3,
    overlapX: 1,
    overlapY: 1,
    tolerance: 0.25,
    seed: 7,
    wrap: false,
  };

  const result = quilt.synthesize(source, options);

  c.check(result.placements.length > 0, "synthesis produced placements");
  c.check(
    result.data.constructor === Uint8ClampedArray,
    "data is Uint8ClampedArray"
  );
  c.check(
    result.provenance.constructor === Int32Array,
    "provenance is Int32Array"
  );

  const replay = replaySynthesis(source, options, result);

  // Candidate pools, scores and the LCG pick, enumerated one candidate at a
  // time on the small image, must match every recorded placement.
  result.placements.forEach(function (placement, index) {
    const reference = replay.references[index];

    c.check(
      placement.candidateCount === reference.pool.length,
      "placement " + index + " pool size"
    );
    c.check(
      placement.sourceX === reference.pick.sourceX &&
        placement.sourceY === reference.pick.sourceY,
      "placement " + index + " LCG pick"
    );
    c.check(placement.score === reference.pick.error, "placement score");
  });

  // First block: nothing is filled yet, so every fitting source position
  // has error 0 and the whole candidate set enters the pool.
  const first = result.placements[0];

  c.check(first.x === 0 && first.y === 0, "first anchor is (0,0)");
  c.check(first.candidateCount === 4, "first block has all four candidates");
  c.check(first.score === 0, "first block score is zero");

  const firstState = lcgNext(options.seed);

  c.check(
    first.sourceY * 2 + first.sourceX ===
      Math.floor((firstState / U32_MOD) * 4),
    "first pick follows the LCG index formula"
  );

  // Anchor geometry: x advances by patchWidth-overlapX within a row, then y.
  const stepX = options.patchWidth - options.overlapX;
  const stepY = options.patchHeight - options.overlapY;
  const expectedAnchors = [];

  for (let y = 0; y < options.height; y += stepY) {
    for (let x = 0; x < options.width; x += stepX) {
      expectedAnchors.push([x, y]);
    }
  }

  c.check(
    result.placements.length === expectedAnchors.length,
    "anchor count"
  );
  c.check(
    result.placements.every(function (placement, index) {
      return (
        placement.x === expectedAnchors[index][0] &&
        placement.y === expectedAnchors[index][1]
      );
    }),
    "anchors walk row by row"
  );

  // Replayed image and provenance equal the returned buffers exactly.
  let imageDiffs = 0;
  let provenanceDiffs = 0;

  for (let i = 0; i < result.data.length; i++) {
    if (result.data[i] !== replay.data[i]) {
      imageDiffs++;
    }
  }

  for (let i = 0; i < result.provenance.length; i++) {
    if (result.provenance[i] !== replay.provenance[i]) {
      provenanceDiffs++;
    }
  }

  c.check(imageDiffs === 0, "replayed pixels match");
  c.check(provenanceDiffs === 0, "replayed provenance matches");

  // Degradation evidence: double-counting the overlap corner (the cell that
  // belongs to both the vertical and the horizontal overlap) changes the
  // candidate pool on the (2,2) placement, while the production pool stays
  // correct. The snapshot here is the output state just before that block.
  const cornerSource = makeSource(4, 4, 1);
  const cornerOptions = {
    width: 8,
    height: 8,
    patchWidth: 3,
    patchHeight: 3,
    overlapX: 1,
    overlapY: 1,
    tolerance: 0.75,
    seed: 1,
    wrap: false,
  };
  const cornerResult = quilt.synthesize(cornerSource, cornerOptions);
  const cornerPlacement = cornerResult.placements.find(function (placement) {
    return placement.x === 2 && placement.y === 2;
  });
  const cornerIndex = cornerResult.placements.indexOf(cornerPlacement);
  // Snapshot of the output immediately before the target placement.
  const cornerSnapshot = replaySynthesis(
    cornerSource,
    cornerOptions,
    cornerResult,
    cornerIndex
  );
  const cornerCandidates = [];

  for (let sourceY = 0; sourceY <= 1; sourceY++) {
    for (let sourceX = 0; sourceX <= 1; sourceX++) {
      let error = 0;
      let cornerError = 0;

      for (let localY = 0; localY < 3; localY++) {
        for (let localX = 0; localX < 3; localX++) {
          const outputIndex = (2 + localY) * 8 + (2 + localX);

          // Only real filled cells count; unfilled ones are never black.
          if (!cornerSnapshot.filled[outputIndex]) {
            continue;
          }

          const sourceOffset =
            ((sourceY + localY) * 4 + (sourceX + localX)) * 4;
          const cellError = rgbSquared(
            cornerSnapshot.data,
            outputIndex * 4,
            cornerSource.data,
            sourceOffset
          );

          error += cellError;

          // The buggy metric counts the shared corner (local 0,0) twice.
          if (localX === 0 && localY === 0) {
            cornerError = cellError;
          }
        }
      }

      cornerCandidates.push({
        sourceX: sourceX,
        sourceY: sourceY,
        error: error,
        inflated: error + cornerError,
      });
    }
  }

  const correctMin = Math.min.apply(
    null,
    cornerCandidates.map(function (candidate) {
      return candidate.error;
    })
  );
  const inflatedMin = Math.min.apply(
    null,
    cornerCandidates.map(function (candidate) {
      return candidate.inflated;
    })
  );
  const correctPool = cornerCandidates.filter(function (candidate) {
    return candidate.error <= correctMin * 1.75;
  });
  const inflatedPool = cornerCandidates.filter(function (candidate) {
    return candidate.inflated <= inflatedMin * 1.75;
  });

  c.check(
    cornerPlacement.candidateCount === correctPool.length &&
      correctPool.length === 2,
    "corner placement keeps the correct two-candidate pool"
  );
  c.check(
    inflatedPool.length === 1,
    "double-counting the corner shrinks the pool and is detectable"
  );

  // minError 0: tolerance cannot admit any non-exact candidate.
  const periodicSourceData = [];

  for (let y = 0; y < 4; y++) {
    for (let x = 0; x < 4; x++) {
      const red = x === 0 || x === 2 ? 10 : x === 1 ? 80 : 200;
      periodicSourceData.push(red, 30 + y * 5, 60, 255);
    }
  }

  const exactSource = { width: 4, height: 4, data: periodicSourceData };
  const exactResult = quilt.synthesize(exactSource, {
    width: 8,
    height: 8,
    patchWidth: 3,
    patchHeight: 3,
    overlapX: 1,
    overlapY: 1,
    tolerance: 100,
    seed: 2,
    wrap: false,
  });

  c.check(
    exactResult.placements[1].score === 0 &&
      exactResult.placements[1].candidateCount === 1,
    "zero minimum keeps only exact matches despite huge tolerance"
  );
  c.check(
    exactResult.placements.every(function (placement) {
      return placement.score === 0 || placement.candidateCount >= 1;
    }),
    "all placements resolved"
  );

  // Plain arrays and TypedArrays are interchangeable inputs.
  const typedSource = {
    width: 4,
    height: 4,
    data: Uint8ClampedArray.from(source.data),
  };
  const arrayResult = quilt.synthesize(source, options);
  const typedResult = quilt.synthesize(typedSource, options);

  c.check(
    typedResult.data.length === arrayResult.data.length &&
      typedResult.data.every(function (value, index) {
        return value === arrayResult.data[index];
      }),
    "array and TypedArray sources synthesize identically"
  );

  // Inputs are not mutated and each result owns its buffers.
  const sourceCopy = source.data.slice();

  quilt.synthesize(source, options);
  c.check(
    source.data.every(function (value, index) {
      return value === sourceCopy[index];
    }),
    "source data is not mutated"
  );

  const ownedA = quilt.synthesize(source, options);
  const ownedB = quilt.synthesize(source, options);

  c.check(ownedA.data !== ownedB.data, "results own separate data buffers");
  c.check(
    ownedA.provenance !== ownedB.provenance,
    "results own separate provenance buffers"
  );
  ownedA.data[0] = 254;
  c.check(ownedB.data[0] !== 254, "mutating one result leaves the other intact");

  // Determinism: identical inputs reproduce identical outputs, while the
  // LCG (not Math.random) drives every pick.
  const rerun = quilt.synthesize(source, options);

  c.check(
    rerun.data.every(function (value, index) {
      return value === result.data[index];
    }) &&
      JSON.stringify(rerun.placements) === JSON.stringify(result.placements),
    "same seed is reproducible"
  );

  // Illegal inputs throw TypeError/RangeError and never return half output.
  function mustThrow(factory) {
    let threw = null;

    try {
      factory();
    } catch (error) {
      threw = error;
    }

    c.check(threw !== null, "illegal input threw");
    c.check(
      threw instanceof TypeError || threw instanceof RangeError,
      "illegal input error type"
    );
  }

  const base = {
    width: 8,
    height: 8,
    patchWidth: 3,
    patchHeight: 3,
    overlapX: 1,
    overlapY: 1,
    tolerance: 0,
    seed: 0,
    wrap: false,
  };

  mustThrow(function () {
    quilt.synthesize({ width: 1, height: 4, data: new Array(16).fill(0) }, base);
  });
  mustThrow(function () {
    quilt.synthesize(source, Object.assign({}, base, { width: 5 }));
  });
  mustThrow(function () {
    quilt.synthesize(source, Object.assign({}, base, { patchWidth: 2 }));
  });
  mustThrow(function () {
    quilt.synthesize(source, Object.assign({}, base, { patchWidth: 5 }));
  });
  mustThrow(function () {
    quilt.synthesize(source, Object.assign({}, base, { patchWidth: 8 }));
  });
  mustThrow(function () {
    quilt.synthesize(source, Object.assign({}, base, { overlapX: 0 }));
  });
  mustThrow(function () {
    quilt.synthesize(
      source,
      Object.assign({}, base, { overlapX: 3, patchWidth: 3 })
    );
  });
  mustThrow(function () {
    quilt.synthesize(source, Object.assign({}, base, { tolerance: -1 }));
  });
  mustThrow(function () {
    quilt.synthesize(source, Object.assign({}, base, { tolerance: Infinity }));
  });
  mustThrow(function () {
    quilt.synthesize(source, Object.assign({}, base, { seed: -1 }));
  });
  mustThrow(function () {
    quilt.synthesize(source, Object.assign({}, base, { seed: U32_MOD }));
  });
  mustThrow(function () {
    quilt.synthesize(source, Object.assign({}, base, { wrap: "yes" }));
  });
  mustThrow(function () {
    quilt.synthesize(
      { width: 4, height: 4, data: source.data.slice(0, 15) },
      base
    );
  });
  mustThrow(function () {
    const bad = source.data.slice();
    bad[0] = 256;
    quilt.synthesize({ width: 4, height: 4, data: bad }, base);
  });
};

groups.cuts = function (c) {
  // Hand-built 3x2 case where independent per-cell greed gets stuck at a
  // high-energy labeling and the global cut finds the cheap one.
  const deltaR = [0, 1, 3, 0, 4, 2];
  const d = deltaR.map(function (value) {
    return value * value;
  });
  const filled = new Uint8Array(6).fill(1);
  const forceOld = new Uint8Array(6);
  const forceNew = Uint8Array.from([0, 0, 0, 0, 0, 1]);

  forceOld[0] = 1;

  // Only the red channel changes, green/blue stay fixed, so the RGB squared
  // difference per cell equals deltaR^2 exactly.
  const handOld = new Array(6 * 4);
  const handNew = new Array(6 * 4);

  for (let i = 0; i < 6; i++) {
    handOld[i * 4] = 10;
    handOld[i * 4 + 1] = 10;
    handOld[i * 4 + 2] = 10;
    handOld[i * 4 + 3] = 255;
    handNew[i * 4] = 10 + deltaR[i];
    handNew[i * 4 + 1] = 10;
    handNew[i * 4 + 2] = 10;
    handNew[i * 4 + 3] = 255;
  }

  const handProblem = {
    width: 3,
    height: 2,
    oldRGBA: handOld,
    newRGBA: handNew,
    filled: filled,
    forceOld: forceOld,
    forceNew: forceNew,
  };
  const handCut = quilt.cut(handProblem);
  const handBrute = bruteCut(handProblem);
  const greedyLabels = greedyCut(handProblem, d);
  const greedyEnergy = energyOfLabels(handProblem, greedyLabels);

  c.check(handCut.energy === 1, "global cut finds the energy-1 solution");
  c.check(
    handCut.energy === handBrute.best,
    "hand case matches exhaustive optimum"
  );
  c.check(greedyEnergy === 30, "per-cell greedy is stuck at energy 30");
  c.check(
    greedyEnergy > handCut.energy,
    "a union of greedy local decisions is detectably worse than the global cut"
  );
  c.check(
    handCut.labels.constructor === Uint8Array,
    "labels are Uint8Array"
  );

  function assertOptimal(problem, label) {
    const cut = quilt.cut(problem);
    const brute = bruteCut(problem);

    c.check(cut.energy === brute.best, label + ": energy is the global minimum");
    c.check(
      energyOfLabels(problem, cut.labels) === cut.energy,
      label + ": returned energy matches the returned labeling"
    );
    c.check(
      energyOfLabels(problem, cut.labels) === brute.best,
      label + ": labeling achieves the optimum"
    );

    const cells = problem.width * problem.height;

    for (let i = 0; i < cells; i++) {
      if (!problem.filled[i]) {
        c.check(cut.labels[i] === 1, label + ": unfilled cell forced new");
      }

      if (problem.forceOld[i]) {
        c.check(cut.labels[i] === 0, label + ": forceOld terminal honored");
      }

      if (problem.forceNew[i]) {
        c.check(cut.labels[i] === 1, label + ": forceNew terminal honored");
      }
    }

    const again = quilt.cut(problem);

    c.check(
      again.energy === cut.energy &&
        Array.from(again.labels).every(function (value, index) {
          return value === cut.labels[index];
        }),
      label + ": repeated runs are identical"
    );
  }

  // L-shaped filled region on 3x3 (bottom row plus left column).
  const lFilled = Uint8Array.from([1, 0, 0, 1, 0, 0, 1, 1, 1]);
  const lOld = [20, 0, 0, 40, 0, 0, 60, 80, 100];
  const lNew = [30, 90, 90, 35, 90, 90, 70, 70, 110];

  assertOptimal(
    rgbaProblem(3, 3, lOld, lNew, lFilled, undefined, undefined, "different"),
    "L-shaped filled region"
  );

  // Filled ring with a hole in the center.
  const holeFilled = Uint8Array.from([1, 1, 1, 1, 0, 1, 1, 1, 1]);
  const holeOld = [10, 20, 30, 40, 0, 60, 70, 80, 90];
  const holeNew = [25, 15, 40, 30, 200, 55, 75, 60, 95];
  const holeForceNew = new Uint8Array(9);

  holeForceNew[4] = 1;
  assertOptimal(
    rgbaProblem(
      3,
      3,
      holeOld,
      holeNew,
      holeFilled,
      undefined,
      holeForceNew,
      "different"
    ),
    "filled ring with hole"
  );

  // Zero-cost cells: old and new identical on part of the grid.
  const zeroFilled = new Uint8Array(8).fill(1);
  const zeroOld = [5, 5, 5, 5, 5, 5, 5, 5];
  const zeroNew = [5, 9, 5, 9, 5, 9, 5, 9];

  assertOptimal(
    rgbaProblem(4, 2, zeroOld, zeroNew, zeroFilled, undefined, undefined, "identical"),
    "zero-cost edges"
  );

  // Alpha differs on every pixel but must never enter the energy: the
  // alpha-stripped twin problem returns the same energy.
  const alphaFilled = new Uint8Array(6).fill(1);
  const alphaOld = [12, 18, 24, 30, 36, 42];
  const alphaNew = [20, 16, 30, 28, 50, 40];
  const alphaProblemA = rgbaProblem(
    3,
    2,
    alphaOld,
    alphaNew,
    alphaFilled,
    undefined,
    undefined,
    "different"
  );
  const alphaProblemB = rgbaProblem(
    3,
    2,
    alphaOld,
    alphaNew,
    alphaFilled,
    undefined,
    undefined,
    "identical"
  );

  assertOptimal(alphaProblemA, "alpha-bearing pixels");
  c.check(
    quilt.cut(alphaProblemA).energy === quilt.cut(alphaProblemB).energy,
    "alpha never contributes to the cut energy"
  );

  // Randomized exhaustive sweep over grids up to 12 cells, including
  // terminals, holes and zero-cost cells.
  const random = makeLcg(99);
  const shapes = [
    [2, 2],
    [3, 2],
    [2, 3],
    [3, 3],
    [4, 3],
    [3, 4],
    [2, 5],
  ];

  for (let trial = 0; trial < 24; trial++) {
    const shape = shapes[trial % shapes.length];
    const width = shape[0];
    const height = shape[1];
    const cells = width * height;
    const old = [];
    const next = [];
    const trialFilled = new Uint8Array(cells);
    const trialForceOld = new Uint8Array(cells);
    const trialForceNew = new Uint8Array(cells);

    for (let i = 0; i < cells; i++) {
      old.push(Math.floor(random() * 64));
      const identical = random() < 0.2;
      next.push(identical ? old[i] : old[i] + Math.floor(random() * 40));
      trialFilled[i] = random() < 0.75 ? 1 : 0;
    }

    // Guarantee at least one filled cell so terminals are meaningful.
    trialFilled[0] = 1;

    for (let i = 0; i < cells; i++) {
      if (!trialFilled[i]) {
        continue;
      }

      const roll = random();

      if (roll < 0.15) {
        trialForceOld[i] = 1;
      } else if (roll < 0.3) {
        trialForceNew[i] = 1;
      }
    }

    assertOptimal(
      rgbaProblem(
        width,
        height,
        old,
        next,
        trialFilled,
        trialForceOld,
        trialForceNew,
        trial % 2 === 0 ? "different" : "identical"
      ),
      "random trial " + trial
    );
  }

  // Conflicting terminals are rejected.
  const conflictFilled = new Uint8Array(4).fill(1);
  const conflictOld = new Uint8Array(4);
  const conflictNew = new Uint8Array(4);

  conflictOld[0] = 1;
  conflictNew[0] = 1;

  let conflictError = null;

  try {
    quilt.cut(
      rgbaProblem(
        2,
        2,
        [1, 2, 3, 4],
        [5, 6, 7, 8],
        conflictFilled,
        conflictOld,
        conflictNew,
        "identical"
      )
    );
  } catch (error) {
    conflictError = error;
  }

  c.check(conflictError instanceof RangeError, "terminal conflict throws RangeError");

  // Unfilled cells carry d = 0 even when the colors differ wildly.
  const unfilledProblem = rgbaProblem(
    2,
    2,
    [0, 0, 0, 0],
    [255, 255, 255, 255],
    Uint8Array.from([1, 0, 0, 0]),
    undefined,
    undefined,
    "identical"
  );
  const unfilledCut = quilt.cut(unfilledProblem);

  c.check(unfilledCut.energy === 0, "unfilled cells add zero edge cost");
  c.check(
    unfilledCut.labels[1] === 1 && unfilledCut.labels[2] === 1,
    "unfilled cells are labeled new"
  );

  // cut() validates its own arguments.
  function cutMustThrow(problem) {
    let error = null;

    try {
      quilt.cut(problem);
    } catch (caught) {
      error = caught;
    }

    c.check(error !== null, "bad cut problem threw");
    c.check(
      error instanceof TypeError || error instanceof RangeError,
      "bad cut problem error type"
    );
  }

  cutMustThrow(null);
  cutMustThrow({
    width: 0,
    height: 2,
    oldRGBA: new Array(0),
    newRGBA: new Array(0),
    filled: new Uint8Array(0),
  });
  cutMustThrow({
    width: 2,
    height: 2,
    oldRGBA: new Array(15).fill(0),
    newRGBA: new Array(16).fill(0),
    filled: new Uint8Array(4),
  });
  cutMustThrow({
    width: 2,
    height: 2,
    oldRGBA: new Array(16).fill(NaN),
    newRGBA: new Array(16).fill(0),
    filled: new Uint8Array(4),
  });
};

groups.periodic = function (c) {
  const source = makeSource(6, 5, 13);
  const options = {
    width: 10,
    height: 9,
    patchWidth: 4,
    patchHeight: 4,
    overlapX: 1,
    overlapY: 1,
    tolerance: 0.2,
    seed: 21,
    wrap: true,
  };

  const result = quilt.synthesize(source, options);

  // Anchor walk crosses both output boundaries: last anchors sit at 9/6.
  const stepX = 3;
  const stepY = 3;
  const expectedX = [];
  const expectedY = [];

  for (let x = 0; x < options.width; x += stepX) {
    expectedX.push(x);
  }

  for (let y = 0; y < options.height; y += stepY) {
    expectedY.push(y);
  }

  c.check(
    expectedX[expectedX.length - 1] + options.patchWidth > options.width,
    "x anchors cross the boundary"
  );
  c.check(
    expectedY[expectedY.length - 1] + options.patchHeight > options.height,
    "y anchors cross the boundary"
  );

  let anchorIndex = 0;

  for (const y of expectedY) {
    for (const x of expectedX) {
      const placement = result.placements[anchorIndex++];

      c.check(
        placement.x === x && placement.y === y,
        "wrap anchor enumeration"
      );
      c.check(
        placement.labels.length ===
          options.patchWidth * options.patchHeight,
        "wrap blocks keep their full local size"
      );
    }
  }

  // Every output pixel traces to one source pixel, RGBA copied as a group.
  for (let i = 0; i < result.width * result.height; i++) {
    const provenanceIndex = result.provenance[i];

    c.check(
      provenanceIndex >= 0 && provenanceIndex < source.width * source.height,
      "wrap provenance in source range"
    );

    for (let k = 0; k < 4; k++) {
      c.check(
        result.data[i * 4 + k] === source.data[provenanceIndex * 4 + k],
        "wrap pixel group copied from its provenance"
      );
    }
  }

  // Independent modulo replay of every recorded label.
  const replay = replaySynthesis(source, options, result);
  let wrapDiffs = 0;

  for (let i = 0; i < result.data.length; i++) {
    if (result.data[i] !== replay.data[i]) {
      wrapDiffs++;
    }
  }

  c.check(wrapDiffs === 0, "modulo replay reproduces the wrap image");

  // The block crossing BOTH axes (anchor 9,6) writes through modulo on
  // every side; verify its local cells land on wrapped coordinates.
  const corner = result.placements.find(function (placement) {
    return placement.x === 9 && placement.y === 6;
  });

  c.check(corner !== undefined, "double-axis crossing placement exists");

  for (let localY = 0; localY < options.patchHeight; localY++) {
    for (let localX = 0; localX < options.patchWidth; localX++) {
      const localIndex = localY * options.patchWidth + localX;

      if (corner.labels[localIndex] !== 1) {
        continue;
      }

      const outputX = (corner.x + localX) % options.width;
      const outputY = (corner.y + localY) % options.height;
      const outputIndex = outputY * options.width + outputX;
      const sourcePixel =
        (corner.sourceY + localY) * source.width +
        (corner.sourceX + localX);

      c.check(
        result.provenance[outputIndex] === sourcePixel,
        "double-axis wrap provenance"
      );
    }
  }

  // Terminal rules under wrap, derived independently from the replay
  // snapshot: unfilled covered cells go new; a filled cell whose wrapped
  // four-neighbour lies outside the block goes old.
  const filled = replay.filled;

  // Rebuild the filled state step by step so the rules are checked at the
  // moment each placement is applied.
  const timedFilled = new Uint8Array(options.width * options.height);

  for (const placement of result.placements) {
    const blockWidth = options.patchWidth;
    const blockHeight = options.patchHeight;

    const covered = function (x, y) {
      const localX = (x - placement.x + options.width) % options.width;

      if (localX >= blockWidth) {
        return false;
      }

      const localY = (y - placement.y + options.height) % options.height;

      return localY < blockHeight;
    };

    for (let localY = 0; localY < blockHeight; localY++) {
      for (let localX = 0; localX < blockWidth; localX++) {
        const localIndex = localY * blockWidth + localX;
        const outputX = (placement.x + localX) % options.width;
        const outputY = (placement.y + localY) % options.height;
        const outputIndex = outputY * options.width + outputX;

        if (!timedFilled[outputIndex]) {
          c.check(
            placement.labels[localIndex] === 1,
            "wrap unfilled covered cell is forced new"
          );
          continue;
        }

        const neighbours = [
          [outputX - 1, outputY],
          [outputX + 1, outputY],
          [outputX, outputY - 1],
          [outputX, outputY + 1],
        ];
        let anchoredOld = false;

        for (const neighbour of neighbours) {
          const nx = (neighbour[0] + options.width) % options.width;
          const ny = (neighbour[1] + options.height) % options.height;
          const neighbourIndex = ny * options.width + nx;

          if (timedFilled[neighbourIndex] && !covered(nx, ny)) {
            anchoredOld = true;
            break;
          }
        }

        if (anchoredOld) {
          c.check(
            placement.labels[localIndex] === 0,
            "wrap outside-neighbour cell is forced old"
          );
        }
      }
    }

    if (!placement.skipped) {
      for (let localY = 0; localY < blockHeight; localY++) {
        for (let localX = 0; localX < blockWidth; localX++) {
          const localIndex = localY * blockWidth + localX;

          if (placement.labels[localIndex] !== 1) {
            continue;
          }

          const outputX = (placement.x + localX) % options.width;
          const outputY = (placement.y + localY) % options.height;
          timedFilled[outputY * options.width + outputX] = 1;
        }
      }
    }
  }

  c.check(
    filled.every(function (value) {
      return value === 1;
    }),
    "wrap output fully filled"
  );

  // Non-wrap mode clips edge blocks instead of modulo-mapping them.
  const clipOptions = Object.assign({}, options, { wrap: false });
  const clipResult = quilt.synthesize(source, clipOptions);
  const clipped = clipResult.placements.find(function (placement) {
    return placement.x === 9 && placement.y === 6;
  });

  c.check(
    clipped.labels.length === 1 * 3,
    "clipped block uses its effective size"
  );

  let clipDiffs = 0;
  const clipReplay = replaySynthesis(source, clipOptions, clipResult);

  for (let i = 0; i < clipResult.data.length; i++) {
    if (clipResult.data[i] !== clipReplay.data[i]) {
      clipDiffs++;
    }
  }

  c.check(clipDiffs === 0, "clipped replay matches");

  // The two modes genuinely produce different geometry.
  c.check(
    result.placements.some(function (placement, index) {
      return (
        placement.labels.length !== clipResult.placements[index].labels.length
      );
    }),
    "wrap and clip modes differ"
  );
};

groups.replay = function (c) {
  const source = makeSource(5, 5, 31);
  const options = {
    patchWidth: 4,
    patchHeight: 4,
    overlapX: 2,
    overlapY: 2,
    tolerance: 0.3,
    seed: 123456,
    wrap: false,
  };

  const standalone = quilt.synthesize(
    source,
    Object.assign({}, options, { width: 12, height: 10 })
  );

  // Public surface.
  c.check(typeof tgen.quilt === "function", "tgen.quilt is exposed");
  c.check(tgen.quilt === quilt.synthesize, "tgen.quilt is synthesize");
  c.check(typeof tgen.cut === "function", "tgen.cut is exposed");
  c.check(typeof tgen.effects.quilt === "function", "quilt effect registered");

  // do() replaces the texture and stays chainable.
  const generator = tgen.init(12, 10, "clamped");
  const seedBefore = generator.calc.seed;
  const returned = generator.do("quilt", { source: source, options: options });

  c.check(returned === generator, "do returns the generator for chaining");
  c.check(
    generator.texture.data.constructor === Uint8ClampedArray,
    "texture holds the quilt Uint8ClampedArray"
  );

  let doDiffs = 0;

  for (let i = 0; i < standalone.data.length; i++) {
    if (generator.texture.data[i] !== standalone.data[i]) {
      doDiffs++;
    }
  }

  c.check(doDiffs === 0, "do() pixels equal standalone synthesize");
  c.check(
    generator.calc.seed === seedBefore,
    "calc.seed is unchanged across quilt (undefined start)"
  );

  // Saved params survive a JSON round trip and render() replays them.
  const config = JSON.parse(JSON.stringify(generator.params()));
  const item = config.items[0];

  c.check(item[1] === "quilt", "quilt effect stored in params");
  c.check(Array.isArray(item[2].source.data), "stored source is a plain array");
  c.check(
    item[2].source.data.length === source.width * source.height * 4,
    "stored source keeps every component"
  );
  c.check(item[2].placements === undefined, "placements are not persisted");
  c.check(item[2].labels === undefined, "cut labels are not persisted");
  c.check(item[2].energy === undefined, "cut energy is not persisted");
  c.check(item[2].provenance === undefined, "provenance is not persisted");

  const replayed = tgen.init(12, 10, "clamped").render(config);
  let renderDiffs = 0;

  for (let i = 0; i < standalone.data.length; i++) {
    if (replayed.texture.data[i] !== standalone.data[i]) {
      renderDiffs++;
    }
  }

  c.check(renderDiffs === 0, "render() after JSON replay matches standalone");

  // Two full do/render walks with the same seed are identical.
  const walkA = tgen
    .init(12, 10, "clamped")
    .do("quilt", { source: source, options: options });
  const walkB = tgen
    .init(12, 10, "clamped")
    .do("quilt", { source: source, options: options });

  c.check(
    Array.from(walkA.texture.data).every(function (value, index) {
      return value === walkB.texture.data[index];
    }),
    "same seed repeats through do()"
  );

  // Generators do not share buffers.
  c.check(
    walkA.texture.data !== walkB.texture.data,
    "generators own distinct textures"
  );
  walkA.texture.data[0] = 7;
  c.check(walkB.texture.data[0] !== 7, "two generators do not influence each other");

  // calc.seed is also preserved when the generator already consumed randoms.
  const seeded = tgen.init(12, 10, "limitless");

  seeded.do("noise", { seed: 777, mode: "monochrome", blend: "" });
  const numericSeed = seeded.calc.seed;

  seeded.do("quilt", {
    source: source,
    options: Object.assign({}, options, { width: 12, height: 10 }),
  });
  c.check(
    seeded.calc.seed === numericSeed,
    "calc.seed unchanged across quilt after a seeded effect"
  );

  // Placement records carry every replay field with the right types.
  const requiredKeys = [
    "x",
    "y",
    "sourceX",
    "sourceY",
    "candidateCount",
    "score",
    "energy",
    "skipped",
    "labels",
  ];

  for (const placement of standalone.placements) {
    for (const key of requiredKeys) {
      c.check(key in placement, "placement records " + key);
    }

    c.check(
      placement.labels.constructor === Uint8Array,
      "placement labels are Uint8Array"
    );
    c.check(typeof placement.skipped === "boolean", "skipped is boolean");
  }

  // Independent replay from placements alone, both wrap modes.
  for (const wrap of [false, true]) {
    const replayOptions = Object.assign({}, options, {
      width: 12,
      height: 10,
      wrap: wrap,
    });
    const synthesized = quilt.synthesize(source, replayOptions);
    const replay = replaySynthesis(source, replayOptions, synthesized);
    let pixelDiffs = 0;
    let provenanceDiffs = 0;

    for (let i = 0; i < synthesized.data.length; i++) {
      if (synthesized.data[i] !== replay.data[i]) {
        pixelDiffs++;
      }
    }

    for (let i = 0; i < synthesized.provenance.length; i++) {
      if (synthesized.provenance[i] !== replay.provenance[i]) {
        provenanceDiffs++;
      }
    }

    c.check(
      pixelDiffs === 0 && provenanceDiffs === 0,
      "placement-only replay matches for wrap=" + wrap
    );

    for (let i = 0; i < synthesized.width * synthesized.height; i++) {
      const sourcePixel = synthesized.provenance[i];

      for (let k = 0; k < 4; k++) {
        c.check(
          synthesized.data[i * 4 + k] ===
            source.data[sourcePixel * 4 + k],
          "final pixel and provenance agree"
        );
      }
    }
  }

  // A dense layout produces skipped placements; replay must honor them and
  // the all-filled center rule must be visible in the recorded labels.
  const denseSource = makeSource(6, 6, 3);
  const denseOptions = {
    width: 12,
    height: 12,
    patchWidth: 4,
    patchHeight: 4,
    overlapX: 3,
    overlapY: 3,
    tolerance: 0,
    seed: 3,
    wrap: false,
  };
  const dense = quilt.synthesize(denseSource, denseOptions);
  const skipped = dense.placements.filter(function (placement) {
    return placement.skipped;
  });

  c.check(skipped.length > 0, "dense layout has skipped placements");

  for (const placement of skipped) {
    c.check(
      placement.labels.every(function (label) {
        return label === 0;
      }),
      "skipped placement writes nothing"
    );
    c.check(placement.energy === 0, "skipped placement runs no cut");
  }

  const denseReplay = replaySynthesis(denseSource, denseOptions, dense);
  let denseDiffs = 0;

  for (let i = 0; i < dense.data.length; i++) {
    if (dense.data[i] !== denseReplay.data[i]) {
      denseDiffs++;
    }
  }

  c.check(denseDiffs === 0, "replay honors skipped placements");

  // Center-cell rule: on a non-skipped all-filled placement the effective
  // center cell is forced to the new label.
  const allFilledIndex = dense.placements.findIndex(function (placement, index) {
    return !placement.skipped && denseReplay.references[index].allFilled;
  });
  const allFilledPlacement = dense.placements[allFilledIndex];
  const allFilledReference = denseReplay.references[allFilledIndex];

  c.check(allFilledPlacement !== undefined, "an all-filled placement exists");
  const center =
    Math.floor(allFilledReference.blockHeight / 2) *
      allFilledReference.blockWidth +
    Math.floor(allFilledReference.blockWidth / 2);

  c.check(
    allFilledPlacement.labels[center] === 1,
    "all-filled placement forces its center new"
  );
};

module.exports = groups;
