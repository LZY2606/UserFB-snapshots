'use strict';

/**
 * @license
 * Copyright 2026 The Dygraphs Authors
 * MIT-licenced: https://opensource.org/license/MIT
 */

/**
 * @fileoverview Geometry helpers for the opt-in `visibleYRange` option.
 *
 * When `visibleYRange` is enabled, the automatic Y range for each axis is
 * derived from the geometry that is actually drawn inside the current X
 * window (the closed `dateWindow` interval, or the whole data domain when
 * there is no dateWindow). The adjacent, out-of-window samples that
 * dygraphs keeps for drawing (the boundary points in `boundaryIds_`) are
 * still used -- their segments are clipped to the window -- but their full
 * integer Y values no longer inflate the range.
 *
 * The connectivity rules here mirror DygraphCanvasRenderer._drawSeries so
 * that the range covers exactly the stroked line/step geometry:
 *
 * - a straight segment joins two consecutive valid samples in the same
 *   run (null/NaN samples break the run);
 * - with `connectSeparatedPoints`, `null` samples are skipped by the
 *   renderer's predicate and the surrounding valid samples are joined,
 *   while raw `NaN` samples still break the stroke;
 * - `stepPlot` holds the previous Y value horizontally to the next X and
 *   jumps vertically at that (right-hand) X, so a window edge sitting on
 *   the jump includes both ends of the vertical segment.
 *
 * Stacked graphs do not use the raw `yval` values: gatherDatasets_ has
 * already run Dygraph.stackPoints_ (including the stackedGraphNaNFill
 * semantics) and each point carries its actual cumulative `yval_stacked`
 * polyline. The axis range unions the clipped stacked polylines and the
 * zero baseline -- it is never computed by summing per-series ranges.
 */

/**
 * A Y sample is drawable when it is a finite number. This matches the
 * `y === null || isNaN(y)` skip in DefaultHandler.getExtremeYValues and the
 * NaN-canvasy break in DygraphCanvasRenderer._drawSeries (Infinity is not
 * painted by the canvas either).
 *
 * @param {*} y
 * @return {boolean}
 */
export function isDrawableY(y) {
  return typeof y === 'number' && Number.isFinite(y);
}

/**
 * Clip the straight segment from (x0, y0) to (x1, y1) to the closed X
 * interval [w0, w1] (a linear Y axis).
 *
 * Returns the two Y values at the endpoints of the clipped portion, or
 * `null` when the segment does not intersect the window. A zero-width
 * vertical segment (x0 === x1, e.g. a step jump or repeated X sample)
 * returns both of its Y endpoints when its X is inside the window.
 *
 * @param {number} x0
 * @param {number} y0
 * @param {number} x1
 * @param {number} y1
 * @param {number} w0
 * @param {number} w1
 * @return {?Array<number>} [yAtLeftClip, yAtRightClip]
 */
export function clipSegmentToWindow(x0, y0, x1, y1, w0, w1) {
  if (!isDrawableY(y0) || !isDrawableY(y1)) return null;

  const loX = Math.min(x0, x1);
  const hiX = Math.max(x0, x1);
  if (hiX < w0 || loX > w1) return null;  // disjoint (closed interval)

  if (x0 === x1) {
    // Vertical / zero-length segment at a single X inside the window.
    return [y0, y1];
  }

  const clipX0 = Math.max(loX, w0);
  const clipX1 = Math.min(hiX, w1);
  const yAt = function (x) {
    const t = (x - x0) / (x1 - x0);
    return y0 + (y1 - y0) * t;
  };
  return [yAt(clipX0), yAt(clipX1)];
}

/**
 * Fold a Y value into a [min, max] accumulator.
 *
 * @param {?Array<number>} range
 * @param {number} y
 * @return {?Array<number>}
 */
function noteY(range, y) {
  if (!isDrawableY(y)) return range;
  if (range === null) return [y, y];
  if (y < range[0]) range[0] = y;
  if (y > range[1]) range[1] = y;
  return range;
}

/**
 * Compute the Y extrema of the line/step geometry that one series draws
 * inside [w0, w1].
 *
 * The input is the series' (possibly window-pruned, boundary-inclusive)
 * point array produced by the data handler; only `xval` and the value key
 * are read, so point indices and original values are never modified.
 *
 * @param {Array<Object>} points Layout/data points for one series.
 * @param {Array<number>} window Closed [w0, w1] X interval.
 * @param {{stepPlot?:boolean, connectSeparatedPoints?:boolean,
 *          valueKey?:string}} [options]
 * @return {?Array<number>} [minY, maxY], or null when no geometry is visible.
 */
export function visibleLineExtremes(points, window, options) {
  options = options || {};
  const stepPlot = !!options.stepPlot;
  const connectSeparatedPoints = !!options.connectSeparatedPoints;
  const valueKey = options.valueKey || 'yval';
  const w0 = window[0];
  const w1 = window[1];

  let range = null;
  const noteClipped = function (x0, y0, x1, y1) {
    const clipped = clipSegmentToWindow(x0, y0, x1, y1, w0, w1);
    if (clipped) {
      range = noteY(range, clipped[0]);
      range = noteY(range, clipped[1]);
    }
  };

  // Mirror DygraphCanvasRenderer._getIteratorPredicate: when
  // connectSeparatedPoints is on, the predicate skips points whose raw
  // `yval` is exactly null. Those points never enter the stroke loop, so
  // the surrounding valid samples are joined. NaN-valued points are not
  // skipped and still hit the NaN-canvasy break.
  const sequence = [];
  for (let i = 0; i < points.length; i++) {
    const p = points[i];
    if (valueKey === 'yval' && connectSeparatedPoints && p.yval === null) {
      continue;
    }
    sequence.push(p);
  }

  let prev = null;  // last point of the current stroked run
  for (let i = 0; i < sequence.length; i++) {
    const p = sequence[i];
    const x = p.xval;
    const y = p[valueKey];

    if (!isDrawableY(y)) {
      // The renderer's missing/NaN branch breaks the run. In step mode it
      // first extends the previous value horizontally to the missing
      // sample's X (see _drawSeries).
      if (stepPlot && prev) {
        noteClipped(prev.xval, prev[valueKey], x, prev[valueKey]);
      }
      prev = null;
      continue;
    }

    // In-window samples contribute their own Y extremum even when they are
    // isolated (no connecting segment).
    if (x >= w0 && x <= w1) {
      range = noteY(range, y);
    }

    if (prev) {
      if (stepPlot) {
        // Right-continuous step semantics: horizontal at the previous Y
        // from the previous X to this X, then the vertical jump at this X
        // from the previous Y to this Y.
        noteClipped(prev.xval, prev[valueKey], x, prev[valueKey]);
        noteClipped(x, prev[valueKey], x, y);
      } else {
        noteClipped(prev.xval, prev[valueKey], x, y);
      }
    }
    prev = p;
  }

  return range;
}

/**
 * Compute the Y extrema of all stacked polylines of one axis inside the
 * window, including the zero baseline that bounds the bottom stacked area.
 *
 * Each entry of `seriesPoints` is the point array of one visible series
 * assigned to the axis; its `yval_stacked` values are the actual cumulative
 * stacked line produced by Dygraph.stackPoints_ with the configured
 * stackedGraphNaNFill. Ranges are clipped after stacking -- per-series raw
 * extrema are never summed or combined separately.
 *
 * @param {Array<Array<Object>>} seriesPoints Point arrays per visible series.
 * @param {Array<number>} window Closed [w0, w1] X interval.
 * @param {Array<boolean>=} stepPlots Per-series stepPlot flags.
 * @return {?Array<number>} [minY, maxY], or null when there is no geometry.
 */
export function visibleStackedAxisRange(seriesPoints, window, stepPlots) {
  let range = [0, 0];  // the zero baseline is always a visible area edge
  let hasGeometry = false;

  for (let i = 0; i < seriesPoints.length; i++) {
    const points = seriesPoints[i];
    if (!points || points.length === 0) continue;
    const r = visibleLineExtremes(points, window, {
      stepPlot: !!(stepPlots && stepPlots[i]),
      valueKey: 'yval_stacked'
    });
    if (r !== null) {
      hasGeometry = true;
      range = noteY(range, r[0]);
      range = noteY(range, r[1]);
    }
  }

  return hasGeometry ? range : null;
}

export default {
  isDrawableY,
  clipSegmentToWindow,
  visibleLineExtremes,
  visibleStackedAxisRange
};
