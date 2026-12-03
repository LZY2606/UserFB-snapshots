/**
 * Reproducible checks for the opt-in `visibleYRange` option.
 *
 * Run with:  node task_support/run-target.cjs
 *   (this file is also imported directly by the runner, which supplies the
 *    `check` assertion bag { ok, equal, deepEqual, notEqual, throws }).
 *
 * All cases drive the real production Dygraph object through task_support
 * model.mjs (the same predraw_/drawGraph_/gatherDatasets_/computeYAxisRanges_
 * /doZoomY_/resetZoom/updateOptions/setVisibility chain used by the browser
 * build); only painting is recorded instead of producing pixels.
 *
 * ---------------------------------------------------------------------------
 * How to see the change in a browser
 * ---------------------------------------------------------------------------
 * 1. Load the (modified) dygraphs sources/build as usual and create a chart
 *    with the new option enabled, e.g.:
 *
 *      new Dygraph(document.getElementById('graph'), data, {
 *        labels: ['x', 'A', 'B'],
 *        dateWindow: [4, 6],          // zoom the X window onto a segment
 *        yRangePad: 0,
 *        visibleYRange: true,         // <-- default is false (old behavior)
 *        animatedZooms: false
 *      });
 *
 * 2. X-zoom (horizontal drag) or call g.updateOptions({ dateWindow:[...] }):
 *    the Y axis now hugs the line segments clipped to the window. With
 *    (0,0)-(10,100) and window [4,6] the axis is exactly [40,60] even though
 *    no sample sits inside the window; the old algorithm stayed [0,100]
 *    because it used the two kept boundary samples.
 * 3. Vertical drag inside the plot (the existing doZoomY_ box gesture) makes
 *    a ratio Y zoom. Then toggle a series off/on from the console
 *    (`g.setVisibility(1, false)` / `g.setVisibility(1, true)`, or wire your
 *    own legend checkboxes) or change the X window: the zoomed interval is
 *    reprojected from the axis's new automatic range. In the A/B stacked
 *    example, box-select [25,75] on auto [0,100], hide B -> [15,45],
 *    restore B -> [25,75].
 * 4. `g.updateOptions({ axes: { y: { valueRange: [20, null] } } })` takes
 *    explicit control of that axis (clearing only its ratio zoom; a null end
 *    keeps the automatic endpoint); `valueRange: null` returns to automatic.
 *    Double-click or `g.resetZoom()` clears every ratio and resets the X
 *    window. `g.updateOptions({ visibleYRange: false })` restores the
 *    historical algorithm and discards the ratios.
 *
 * This file exports the three groups required by task_support/run-target.cjs:
 * clipping, stacking and updates.
 */

import { makeModel, recompute } from '../task_support/model.mjs';
import { clipSegmentToWindow } from '../src/dygraph-visible-y-range.js';

const EPS = 1e-9;

/** Assert a numeric range is close to an expected [low, high] pair. */
function approxRange(check, label, actual, expected) {
  check.ok(Array.isArray(actual) && actual.length === 2,
    `${label}: expected a [low,high] range, got ${JSON.stringify(actual)}`);
  for (let i = 0; i < expected.length; i++) {
    check.ok(Number.isFinite(actual[i]) && Math.abs(actual[i] - expected[i]) < EPS,
      `${label}[${i}] = ${actual[i]} should be ~${expected[i]}`);
  }
}

/**
 * Snapshot the layout data that must be byte-for-byte identical between the
 * legacy (visibleYRange:false) and new (visibleYRange:true) pipelines:
 * boundaryIds and every point's original idx/xval/yval. Normalized x/y and
 * canvas coordinates intentionally differ because the Y scale changes.
 */
function layoutSnapshot(g) {
  return {
    boundaryIds: g.boundaryIds_.map(b => (Array.isArray(b) ? [b[0], b[1]] : b)),
    sets: g.layout_.setNames.map((name, si) => ({
      name,
      points: g.layout_.points[si].map(p => [p.idx, p.xval, p.yval])
    }))
  };
}

/**
 * Build the same fixture twice (old mode vs visibleYRange) and assert the
 * data/layout chain invariants the feature must not touch.
 */
function assertParity(check, data, options, label) {
  const oldG = makeModel(data, { ...options, visibleYRange: false });
  const newG = makeModel(data, { ...options, visibleYRange: true });

  // rawData is the exact array reference handed to the model and its contents
  // (including null/NaN cells) are never rewritten by the feature.
  check.equal(newG.rawData_, data, `${label}: new model keeps rawData reference`);
  check.equal(oldG.rawData_, data, `${label}: old model keeps rawData reference`);
  check.deepEqual(newG.rawData_, data, `${label}: rawData contents unchanged`);

  const oldSnap = layoutSnapshot(oldG);
  const newSnap = layoutSnapshot(newG);
  check.deepEqual(newSnap.boundaryIds, oldSnap.boundaryIds,
    `${label}: boundaryIds match legacy mode`);
  check.equal(newSnap.sets.length, oldSnap.sets.length, `${label}: same visible set count`);
  for (let s = 0; s < oldSnap.sets.length; s++) {
    check.equal(newSnap.sets[s].name, oldSnap.sets[s].name, `${label}: set name ${s}`);
    check.deepEqual(newSnap.sets[s].points, oldSnap.sets[s].points,
      `${label}: points idx/xval/yval match legacy mode for ${oldSnap.sets[s].name}`);
  }
  return { oldG, newG };
}

/* -------------------------------------------------------------------------- */
/* Group 1: clipping -- ordinary lines, stepPlot, gaps, two axes              */
/* -------------------------------------------------------------------------- */

export function clipping({ check }) {
  // --- Pure clipping primitive ------------------------------------------------
  check.deepEqual(clipSegmentToWindow(0, 0, 10, 100, 4, 6), [40, 60],
    'clipSegmentToWindow interpolates the canonical segment to [40,60]');
  check.equal(clipSegmentToWindow(0, 0, 10, 100, 20, 30), null,
    'clipSegmentToWindow reports disjoint windows');
  check.deepEqual(clipSegmentToWindow(4, 0, 4, 100, 4, 4), [0, 100],
    'clipSegmentToWindow keeps both ends of a vertical jump at the edge');

  // --- Canonical task example: window with no sampled point inside -----------
  {
    const data = [[0, 0], [10, 100]];
    const g = makeModel(data, {
      labels: ['x', 'A'], dateWindow: [4, 6], yRangePad: 0, visibleYRange: true
    });
    check.deepEqual(g.yAxisRange(0), [40, 60],
      'linear segment (0,0)-(10,100) clipped to [4,6] gives [40,60] without padding');
    check.equal(g.isZoomed('y'), false, 'plain visible range is not a Y zoom');
  }

  // Same math when an in-window sample exists (it must not change the extrema).
  {
    const g = makeModel([[0, 0], [5, 50], [10, 100]], {
      labels: ['x', 'A'], dateWindow: [4, 6], yRangePad: 0, visibleYRange: true
    });
    check.deepEqual(g.yAxisRange(0), [40, 60],
      'clipped segments plus the in-window sample [5,50] give [40,60]');
  }

  // --- Truly empty sampling windows fall back to [0,1], never neighbor Ys -----
  for (const [w, label] of [[[20, 30], 'right of data'], [[-5, -1], 'left of data']]) {
    const g = makeModel([[0, 0], [10, 100]], {
      labels: ['x', 'A'], dateWindow: w, yRangePad: 0, visibleYRange: true
    });
    check.deepEqual(g.yAxisRange(0), [0, 1],
      `empty window ${label} returns [0,1] instead of the outside samples [0,100]`);
  }

  // --- No dateWindow: clip against the whole domain --------------------------
  {
    const g = makeModel([[0, 0], [10, 100]], {
      labels: ['x', 'A'], yRangePad: 0, visibleYRange: true
    });
    check.deepEqual(g.yAxisRange(0), [0, 100], 'no dateWindow uses the full domain');
  }

  // --- includeZero still applies on top of the clipped geometry --------------
  {
    const g = makeModel([[0, 0], [10, 100]], {
      labels: ['x', 'A'], dateWindow: [4, 6], yRangePad: 0,
      visibleYRange: true, includeZero: true
    });
    check.deepEqual(g.yAxisRange(0), [0, 60], 'includeZero forces the positive clipped range to start at zero');
  }
  {
    const g = makeModel([[0, -100], [10, 0]], {
      labels: ['x', 'A'], dateWindow: [4, 6], yRangePad: 0,
      visibleYRange: true, includeZero: true
    });
    check.deepEqual(g.yAxisRange(0), [-60, 0], 'includeZero forces a negative clipped range to end at zero');
  }

  // --- Default-off preserves the old neighbor-inclusive algorithm ------------
  {
    const g = makeModel([[0, 0], [10, 100]], {
      labels: ['x', 'A'], dateWindow: [4, 6], yRangePad: 0
    });
    check.deepEqual(g.yAxisRange(0), [0, 100],
      'visibleYRange absent keeps the legacy [0,100] neighbor-extreme range');
  }

  // --- stepPlot: hold previous value, vertical jump at the next X -------------
  {
    // Canonical step: horizontal at y=0 from x=0 to x=10, then the jump at
    // x=10 from 0 to 100. Window exactly on the jump X includes both ends.
    const g = makeModel([[0, 0], [4, 0], [10, 100]], {
      labels: ['x', 'A'], dateWindow: [10, 10], yRangePad: 0,
      stepPlot: true, visibleYRange: true
    });
    check.deepEqual(g.yAxisRange(0), [0, 100],
      'step window exactly on the jump X keeps both vertical ends [0,100]');
  }
  {
    // Duplicate X samples encode the vertical jump explicitly at x=4.
    const g = makeModel([[0, 0], [4, 0], [4, 100], [10, 100]], {
      labels: ['x', 'A'], dateWindow: [4, 4], yRangePad: 0,
      stepPlot: true, visibleYRange: true
    });
    check.deepEqual(g.yAxisRange(0), [0, 100],
      'step with a duplicate-X jump at the window edge yields [0,100]');
  }
  {
    // Window strictly before the jump only sees the held y=0 plateau; the
    // x=10 jump (y=100) must not widen the range. The sole zero value goes
    // through dygraphs' standard 0->[0,1] scale safety.
    const g = makeModel([[0, 0], [4, 0], [10, 100]], {
      labels: ['x', 'A'], dateWindow: [4, 6], yRangePad: 0,
      stepPlot: true, visibleYRange: true
    });
    check.deepEqual(g.yAxisRange(0), [0, 1],
      'step window on the held zero plateau does not include the later jump');
  }
  {
    // A non-zero held plateau exercises the sole-value centering rule.
    const g = makeModel([[0, 50], [10, 100]], {
      labels: ['x', 'A'], dateWindow: [4, 6], yRangePad: 0,
      stepPlot: true, visibleYRange: true
    });
    approxRange(check, 'step held y=50 plateau', g.yAxisRange(0), [45, 55]);
  }

  // --- null / NaN breaks and connectSeparatedPoints --------------------------
  const gapData = [[0, 0], [2, 20], [4, null], [6, 60], [8, 80], [10, 100]];
  {
    const g = makeModel(gapData, {
      labels: ['x', 'A'], dateWindow: [3, 7], yRangePad: 0, visibleYRange: true
    });
    check.deepEqual(g.yAxisRange(0), [60, 70],
      'null gap with connectSeparatedPoints=false breaks the stroke; clipped right run is [60,70]');
  }
  {
    const g = makeModel(gapData, {
      labels: ['x', 'A'], dateWindow: [3, 7], yRangePad: 0,
      connectSeparatedPoints: true, visibleYRange: true
    });
    approxRange(check, 'null gap connected', g.yAxisRange(0), [30, 70]);
  }
  const nanGapData = [[0, 0], [2, 20], [4, NaN], [6, 60], [8, 80], [10, 100]];
  {
    const g = makeModel(nanGapData, {
      labels: ['x', 'A'], dateWindow: [3, 7], yRangePad: 0, visibleYRange: true
    });
    check.deepEqual(g.yAxisRange(0), [60, 70],
      'NaN gap breaks the stroke with the default rules');
  }
  {
    const g = makeModel(nanGapData, {
      labels: ['x', 'A'], dateWindow: [3, 7], yRangePad: 0,
      connectSeparatedPoints: true, visibleYRange: true
    });
    check.deepEqual(g.yAxisRange(0), [60, 70],
      'connectSeparatedPoints does not bridge raw NaN gaps (matches the renderer predicate)');
  }

  // --- Left/right axes are computed independently ----------------------------
  {
    const data = [[0, 0, 1000], [10, 100, 2000]];
    const g = makeModel(data, {
      labels: ['x', 'A', 'C'], dateWindow: [4, 6], yRangePad: 0, visibleYRange: true,
      series: { C: { axis: 'y2' } },
      axes: { y2: { independentTicks: true } }
    });
    check.deepEqual(g.yAxisRange(0), [40, 60], 'left axis only sees A clipped geometry [40,60]');
    check.deepEqual(g.yAxisRange(1), [1400, 1600], 'right axis only sees the large C curve [1400,1600]');
  }

  // --- Invariants: rawData / idx / xval / yval / boundaryIds parity ---------
  assertParity(check, [[0, 0], [10, 100]],
    { labels: ['x', 'A'], dateWindow: [4, 6], yRangePad: 0 }, 'line window');
  assertParity(check, [[0, 0], [4, 0], [10, 100]],
    { labels: ['x', 'A'], dateWindow: [10, 10], yRangePad: 0, stepPlot: true }, 'step jump');
  assertParity(check, gapData,
    { labels: ['x', 'A'], dateWindow: [3, 7], yRangePad: 0, connectSeparatedPoints: true },
    'null gap connected');
  assertParity(check, [[0, 0, 1000], [10, 100, 2000]],
    {
      labels: ['x', 'A', 'C'], dateWindow: [4, 6], yRangePad: 0,
      series: { C: { axis: 'y2' } }, axes: { y2: { independentTicks: true } }
    }, 'dual axis');
}

/* -------------------------------------------------------------------------- */
/* Group 2: stacking -- cumulative stacked polylines, NaN fill, zero baseline */
/* -------------------------------------------------------------------------- */

export function stacking({ check }) {
  // --- The task's canonical A/B stacked example ------------------------------
  const stackData = [[0, 0, 100], [10, 100, 0]];
  {
    const g = makeModel(stackData, {
      labels: ['x', 'A', 'B'], dateWindow: [4, 6], yRangePad: 0,
      stackedGraph: true, visibleYRange: true, animatedZooms: false
    });
    check.deepEqual(g.yAxisRange(0), [0, 100],
      'stacked A+B in [4,6]: flat stack top 100 plus zero baseline -> [0,100]');

    // The gathered stacked polylines are the real cumulative lines.
    const aIdx = g.layout_.setNames.indexOf('A');
    const bIdx = g.layout_.setNames.indexOf('B');
    check.deepEqual(g.layout_.points[aIdx].map(p => p.yval_stacked), [100, 100],
      'A (top series) cumulative stacked values are [100,100]');
    check.deepEqual(g.layout_.points[bIdx].map(p => p.yval_stacked), [100, 0],
      'B (bottom series) cumulative stacked values are [100,0]');

    g.setVisibility(1, false); // visibility index 1 == labels[2] == B
    check.deepEqual(g.yAxisRange(0), [0, 60],
      'hiding B rebuilds the stack from visible A only; clipped A + zero -> [0,60]');
    check.deepEqual(g.layout_.points[g.layout_.setNames.indexOf('A')].map(p => p.yval_stacked),
      [0, 100], 'A stack is rebuilt alone with cumulative values [0,100]');

    g.setVisibility(1, true);
    check.deepEqual(g.yAxisRange(0), [0, 100], 'restoring B returns the stacked range [0,100]');
    check.deepEqual(g.layout_.points[g.layout_.setNames.indexOf('A')].map(p => p.yval_stacked),
      [100, 100], 'restoring B restores A cumulative [100,100]');

    // Original data reference/content survive every visibility rebuild.
    check.equal(g.rawData_, stackData, 'stacking keeps the rawData reference');
    check.deepEqual(g.rawData_, stackData, 'stacking never mutates raw data');
  }

  // --- Stacked range is computed after stacking, not by summing per-series ----
  // A is flat 10; B has a leading null. stackedGraphNaNFill='all' forward-fills
  // the leading gap from B's right value (10), making the total top flat 20.
  {
    const data = [[0, 10, null], [10, 10, 10]];
    const allFill = makeModel(data, {
      labels: ['x', 'A', 'B'], dateWindow: [4, 6], yRangePad: 0,
      stackedGraph: true, stackedGraphNaNFill: 'all', visibleYRange: true
    });
    check.deepEqual(allFill.yAxisRange(0), [0, 20],
      "stacked NaN fill 'all' extends the leading B gap; range includes filled top 20");
    check.deepEqual(allFill.rawData_, data,
      'the null cell in rawData is not overwritten by stackedGraphNaNFill');

    const noneFill = makeModel(data, {
      labels: ['x', 'A', 'B'], dateWindow: [4, 6], yRangePad: 0,
      stackedGraph: true, stackedGraphNaNFill: 'none', visibleYRange: true
    });
    check.deepEqual(noneFill.yAxisRange(0), [0, 16],
      "stacked NaN fill 'none' treats the leading gap as zero; clipped top reaches 16");

    const insideFill = makeModel(data, {
      labels: ['x', 'A', 'B'], dateWindow: [4, 6], yRangePad: 0,
      stackedGraph: true, stackedGraphNaNFill: 'inside', visibleYRange: true
    });
    check.deepEqual(insideFill.yAxisRange(0), [0, 16],
      "stacked NaN fill 'inside' does not extend outside the leftmost sample");
  }

  // --- NaN cells are likewise preserved in raw data --------------------------
  {
    const data = [[0, 0, 100], [5, 40, NaN], [10, 100, 0]];
    const g = makeModel(data, {
      labels: ['x', 'A', 'B'], dateWindow: [4, 6], yRangePad: 0,
      stackedGraph: true, visibleYRange: true
    });
    check.ok(Number.isNaN(g.rawData_[1][2]), 'rawData keeps the NaN cell');
    check.equal(g.rawData_[1][1], 40, 'rawData keeps the numeric A cell');
    check.ok(Array.isArray(g.yAxisRange(0)), 'stacked NaN fixture still yields a range');
  }

  // --- A large y2 curve on another axis must not pollute the stacked y -------
  {
    const data = [[0, 0, 100, 10000], [10, 100, 0, 20000]];
    const g = makeModel(data, {
      labels: ['x', 'A', 'B', 'C'], dateWindow: [4, 6], yRangePad: 0,
      stackedGraph: true, visibleYRange: true,
      series: { C: { axis: 'y2' } }, axes: { y2: { independentTicks: true } }
    });
    check.deepEqual(g.yAxisRange(0), [0, 100], 'stacked y axis ignores the large y2 curve');
    // Stacked geometry on y2 is C's own cumulative polyline clipped to the
    // window ([14000,16000]) plus that axis's zero baseline.
    check.deepEqual(g.yAxisRange(1), [0, 16000], 'y2 computes its own stacked clipped range with zero baseline');
  }

  // --- Parity for the stacked pipeline (idx/xval/yval/boundaryIds) -----------
  assertParity(check, stackData,
    {
      labels: ['x', 'A', 'B'], dateWindow: [4, 6], yRangePad: 0,
      stackedGraph: true, animatedZooms: false
    }, 'stacked A/B');
}

/* -------------------------------------------------------------------------- */
/* Group 3: updates -- ratio zoom reprojection, visibility/window/axis       */
/* reassignment, explicit valueRange takeover, reset and feature toggle       */
/* -------------------------------------------------------------------------- */

export function updates({ check }) {
  // --- Canonical ratio gesture: box [25,75] on auto [0,100], hide/restore ----
  {
    const data = [[0, 0, 100], [10, 100, 0]];
    const g = makeModel(data, {
      labels: ['x', 'A', 'B'], dateWindow: [4, 6], yRangePad: 0,
      stackedGraph: true, visibleYRange: true, animatedZooms: false
    });
    // Plot area is {x:0,y:0,w:595,h:400}; pixels (100,300) map through the
    // [0,100] auto range to data [25,75] (same entry point as the browser
    // vertical drag handled by DygraphInteraction.endZoom).
    g.doZoomY_(100, 300);
    check.deepEqual(g.yAxisRange(0), [25, 75], 'first Y box gesture stores/projected [25,75]');
    check.equal(g.isZoomed('y'), true, 'isZoomed(\'y\') is true after the gesture');
    check.deepEqual(g.visibleYZoomRatios_[0], { lo: 0.25, hi: 0.75 },
      'ratios are saved relative to the full auto range [0,100]');

    g.setVisibility(1, false); // hide B -> auto [0,60]
    check.deepEqual(g.yAxisRange(0), [15, 45], 'hide B reprojects .25/.75 onto [0,60] -> [15,45]');
    check.equal(g.isZoomed('y'), true, 'ratio zoom survives a visibility rebuild');

    g.setVisibility(1, true); // restore B -> auto [0,100]
    check.deepEqual(g.yAxisRange(0), [25, 75], 'restore B reprojects back to [25,75]');

    // Temporarily hide every series on the axis: display [0,1], ratios pause
    // but are retained, and the axis still reports zoomed.
    g.setVisibility([0, 1], false);
    check.deepEqual(g.yAxisRange(0), [0, 1], 'axis with no visible geometry shows [0,1]');
    check.equal(g.isZoomed('y'), true, 'isZoomed(\'y\') stays true while the axis is empty');
    check.deepEqual(g.visibleYZoomRatios_[0], { lo: 0.25, hi: 0.75 }, 'paused ratios are not lost');

    g.setVisibility([0, 1], true);
    check.deepEqual(g.yAxisRange(0), [25, 75], 'restoring all series continues ratio reprojection');
  }

  // --- A second box gesture overwrites ratios relative to the CURRENT auto --
  {
    const data = [[0, 0, 100], [10, 100, 0]];
    const g = makeModel(data, {
      labels: ['x', 'A', 'B'], dateWindow: [4, 6], yRangePad: 0,
      stackedGraph: true, visibleYRange: true, animatedZooms: false
    });
    g.doZoomY_(100, 300);                 // ratios .25/.75 on auto [0,100] -> [25,75]
    g.setVisibility(1, false);            // auto [0,60], display [15,45]
    // Drag a new box whose pixels map through the current [15,45] display to
    // data [20,40] (top pixel ~66.67 for y=40, bottom ~333.33 for y=20).
    g.doZoomY_(66.66666666666667, 333.3333333333333);
    approxRange(check, 'second gesture immediate range', g.yAxisRange(0), [20, 40]);
    const r2 = g.visibleYZoomRatios_[0];
    check.ok(r2 && Math.abs(r2.lo - 1 / 3) < EPS && Math.abs(r2.hi - 2 / 3) < EPS,
      `second gesture stores ratios against the current auto [0,60] (got ${JSON.stringify(r2)}), not the original [0,100]`);

    g.setVisibility(1, true);             // auto back to [0,100]
    approxRange(check, 'new ratios after restoring B', g.yAxisRange(0), [100 / 3, 200 / 3]);
  }

  // --- Changing dateWindow via updateOptions reprojects the same ratios -----
  {
    const data = [[0, 0], [10, 100]];
    const g = makeModel(data, {
      labels: ['x', 'A'], dateWindow: [4, 6], yRangePad: 0,
      visibleYRange: true, animatedZooms: false
    });
    // Auto [40,60]; pixels (100,300) map to [45,55] -> ratios .25/.75.
    g.doZoomY_(100, 300);
    check.deepEqual(g.yAxisRange(0), [45, 55], 'gesture on auto [40,60] selects [45,55]');

    g.updateOptions({ dateWindow: [2, 8] });
    check.deepEqual(g.dateWindow_, [2, 8], 'updateOptions updates dateWindow_');
    check.deepEqual(g.yAxisRange(0), [35, 65],
      'new window [2,8] gives auto [20,80]; ratios reproject to [35,65]');

    // block_redraw + explicit recompute() follows the documented model hook.
    g.updateOptions({ dateWindow: [4, 6] }, true);
    recompute(g);
    check.deepEqual(g.yAxisRange(0), [45, 55], 'recompute after blocked update restores [45,55]');
  }

  // --- Ratios reference the includeZero/yRangePad-processed auto range ------
  {
    // Plot height is 400px in the host; yRangePad:8 -> ratio pad 0.02.
    // Clipped data auto [40,60] becomes padded auto [39.6,60.4].
    const g = makeModel([[0, 0], [10, 100]], {
      labels: ['x', 'A'], dateWindow: [4, 6], yRangePad: 8,
      visibleYRange: true, animatedZooms: false
    });
    approxRange(check, 'padded automatic range', g.yAxisRange(0), [39.6, 60.4]);
    g.doZoomY_(100, 300); // pixels map through [39.6,60.4] to [44.8,55.2] -> ratios .25/.75
    approxRange(check, 'gesture projected on padded auto', g.yAxisRange(0), [44.8, 55.2]);
    const r = g.visibleYZoomRatios_[0];
    check.ok(r && Math.abs(r.lo - 0.25) < EPS && Math.abs(r.hi - 0.75) < EPS,
      `ratios are fractions of the padded auto range (got ${JSON.stringify(r)})`);
    // New window [2,8]: clipped auto [20,80] -> padded [18.8,81.2]; ratios reproject.
    g.updateOptions({ dateWindow: [2, 8] });
    approxRange(check, 'padded auto reprojection after window change', g.yAxisRange(0),
      [34.4, 65.6]);
  }

  // --- Reassigning a series between axes keeps the zoom on the axis ----------
  {
    const data = [[0, 0, 1000], [10, 100, 2000]];
    const g = makeModel(data, {
      labels: ['x', 'A', 'C'], dateWindow: [4, 6], yRangePad: 0,
      visibleYRange: true, animatedZooms: false,
      series: { C: { axis: 'y2' } }, axes: { y2: { independentTicks: true } }
    });
    g.doZoomY_(100, 300);
    check.deepEqual(g.yAxisRange(0), [45, 55], 'y axis ratio display [45,55]');
    check.deepEqual(g.yAxisRange(1), [1450, 1550], 'y2 axis ratio display [1450,1550]');

    g.updateOptions({ series: { A: { axis: 'y2' } } });
    check.deepEqual(g.attributes_.seriesForAxis(0), [], 'axis y now has no series');
    check.deepEqual(g.attributes_.seriesForAxis(1), ['A', 'C'], 'axis y2 owns A and C');
    check.deepEqual(g.yAxisRange(0), [0, 1], 'emptied y axis shows [0,1] while its ratio pauses');
    check.equal(g.isZoomed('y'), true, 'axis zoom state survives reassignment');
    check.deepEqual(g.yAxisRange(1), [430, 1210],
      'y2 new auto is the union [40,1600]; its .25/.75 ratio reprojects to [430,1210]');
    check.deepEqual(g.visibleYZoomRatios_[0], { lo: 0.25, hi: 0.75 }, 'y ratio belongs to axis 0');
    check.deepEqual(g.visibleYZoomRatios_[1], { lo: 0.25, hi: 0.75 }, 'y2 ratio belongs to axis 1');

    g.updateOptions({ series: { A: { axis: 'y' } } });
    check.deepEqual(g.yAxisRange(0), [45, 55], 'moving A back reprojects axis-0 ratio to [45,55]');
    check.deepEqual(g.yAxisRange(1), [1450, 1550], 'axis-1 ratio returns to C-only [1450,1550]');
  }

  // --- Explicit valueRange takes over one axis and clears only its ratios ---
  {
    const data = [[0, 0, 100], [10, 100, 0]];
    const g = makeModel(data, {
      labels: ['x', 'A', 'B'], dateWindow: [4, 6], yRangePad: 0,
      stackedGraph: true, visibleYRange: true, animatedZooms: false
    });
    g.doZoomY_(100, 300); // ratio [.25,.75] -> [25,75]
    g.updateOptions({ axes: { y: { valueRange: [20, null] } } });
    check.deepEqual(g.yAxisRange(0), [20, 100],
      'explicit valueRange [20,null]: explicit low wins, null high takes auto 100');
    check.equal(g.visibleYZoomRatios_[0], null, 'setting y valueRange clears only axis-0 ratio');
    check.equal(g.isZoomed('y'), true, 'explicit valueRange still reports zoomed');

    g.updateOptions({ axes: { y: { valueRange: null } } });
    check.deepEqual(g.yAxisRange(0), [0, 100], 'valueRange:null returns to the automatic range');
    check.equal(g.isZoomed('y'), false, 'no valueRange and no ratio -> not zoomed');
    g.setVisibility(1, false);
    check.deepEqual(g.yAxisRange(0), [0, 60],
      'the cleared ratio is not revived when the auto range changes after valueRange:null');
  }
  {
    // Partial explicit range with a null low endpoint on a plain line.
    const g = makeModel([[0, 0], [10, 100]], {
      labels: ['x', 'A'], dateWindow: [4, 6], yRangePad: 0, visibleYRange: true
    });
    g.updateOptions({ axes: { y: { valueRange: [null, 50] } } });
    check.deepEqual(g.yAxisRange(0), [40, 50], 'null low endpoint takes the visible auto low 40');
  }
  {
    // valueRange on y2 clears only the y2 ratio; the y ratio keeps projecting.
    const data = [[0, 0, 1000], [10, 100, 2000]];
    const g = makeModel(data, {
      labels: ['x', 'A', 'C'], dateWindow: [4, 6], yRangePad: 0,
      visibleYRange: true, animatedZooms: false,
      series: { C: { axis: 'y2' } }, axes: { y2: { independentTicks: true } }
    });
    g.doZoomY_(100, 300);
    g.updateOptions({ axes: { y2: { valueRange: [1500, null] } } });
    check.deepEqual(g.yAxisRange(1), [1500, 1600], 'y2 explicit [1500,null] -> [1500,1600]');
    check.equal(g.visibleYZoomRatios_[1], null, 'y2 ratio cleared');
    check.deepEqual(g.yAxisRange(0), [45, 55], 'y ratio untouched and still projected [45,55]');
    g.updateOptions({ axes: { y2: { valueRange: null } } });
    check.deepEqual(g.yAxisRange(1), [1400, 1600], 'y2 returns to its visible auto range');
    check.deepEqual(g.yAxisRange(0), [45, 55], 'y ratio still alive after y2 explicit reset');
  }

  // --- resetZoom clears all ratios AND performs the original X reset --------
  {
    const data = [[0, 0, 100], [10, 100, 0]];
    const g = makeModel(data, {
      labels: ['x', 'A', 'B'], dateWindow: [4, 6], yRangePad: 0,
      stackedGraph: true, visibleYRange: true, animatedZooms: false
    });
    g.doZoomY_(100, 300);
    g.updateOptions({ dateWindow: [2, 8] });
    check.deepEqual(g.yAxisRange(0), [25, 75], 'pre-reset ratio still displayed');

    g.resetZoom();
    check.equal(g.dateWindow_, null, 'resetZoom performs the original X window reset');
    check.equal(g.isZoomed(), false, 'resetZoom clears zoom status for x and y');
    check.deepEqual(g.visibleYZoomRatios_, [], 'resetZoom clears every axis ratio');
    check.deepEqual(g.yAxisRange(0), [0, 100], 'after reset the full-domain stacked auto is [0,100]');

    // Re-windowing must show pure automatic ranges, not the old ratio.
    g.updateOptions({ dateWindow: [4, 6] });
    check.deepEqual(g.yAxisRange(0), [0, 100], 're-window after reset does not revive ratios');
    g.setVisibility(1, false);
    check.deepEqual(g.yAxisRange(0), [0, 60], 'hide B after reset uses the fresh visible auto [0,60]');
  }

  // --- Turning visibleYRange off clears ratios and restores old semantics ---
  {
    const data = [[0, 0, 100], [10, 100, 0]];
    const g = makeModel(data, {
      labels: ['x', 'A', 'B'], dateWindow: [4, 6], yRangePad: 0,
      stackedGraph: true, visibleYRange: true, animatedZooms: false
    });
    g.doZoomY_(100, 300);
    check.deepEqual(g.yAxisRange(0), [25, 75], 'zoom active before toggle');

    g.updateOptions({ visibleYRange: false });
    check.deepEqual(g.visibleYZoomRatios_, [], 'disabling the option clears the ratio store');
    check.deepEqual(g.yAxisRange(0), [0, 100], 'legacy neighbor-inclusive stacked range restored');
    check.equal(g.isZoomed('y'), false, 'legacy absolute gesture state was not retained');

    // The legacy Y gesture now stores an absolute axis.valueRange and the
    // baseline visibility rebuild discards it exactly as before the feature.
    g.doZoomY_(100, 300);
    check.deepEqual(g.yAxisRange(0), [25, 75], 'legacy doZoomY_ still works after disabling');
    check.equal(g.isZoomed('y'), true, 'legacy gesture reports zoomed via axis.valueRange');
    g.setVisibility(1, false);
    check.deepEqual(g.yAxisRange(0), [0, 100], 'legacy visibility predraw discards the absolute gesture zoom');
    check.equal(g.isZoomed('y'), false, 'legacy zoom status cleared by the visibility rebuild');
  }
}
