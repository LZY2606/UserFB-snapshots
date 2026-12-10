/*
 * Copyright 2026 Uber Technologies, Inc.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *         http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
/** @file coverage_fast.h
 * @brief Fast internal equivalents of the polygon fill + paged compaction
 *        pipeline used by the coverage export tool.
 *
 * These entry points are NOT part of the public H3 API (h3api.h is unchanged).
 * They produce the same cell sets and error codes as polygonToCells() and
 * compactCells() for the inputs the export pipeline uses, but rely on
 * pre-indexed polygon edges and the fact that the fill output is sorted.
 */

#ifndef COVERAGE_FAST_H
#define COVERAGE_FAST_H

#include "h3api.h"

/**
 * Fill a polygon with the res-9-style center-containment cell set.
 *
 * Produces exactly the same cells as polygonToCells(polygon, res, flags, out)
 * followed by removal of H3_NULL entries, but writes the result densely.
 *
 * @param polygon  Polygon (outer loop plus optional holes) to fill.
 * @param res      H3 resolution (0-15).
 * @param flags    Polyfill flags (validated exactly like polygonToCells).
 * @param capacity Number of H3Index entries available in out. Use
 *                 maxPolygonToCellsSize() to size it, as the old pipeline did.
 * @param out      Densely written output array (no H3_NULL holes).
 * @param outCount Receives the number of cells written.
 * @return E_SUCCESS, or the same error code polygonToCells would return.
 */
H3Error coveragePolygonToCells(const GeoPolygon *polygon, int res,
                               uint32_t flags, int64_t capacity, H3Index *out,
                               int64_t *outCount);

/**
 * Compact one sorted page of same-resolution cells.
 *
 * Equivalent to compactCells() on a sorted, H3_NULL-free input page: the
 * compacted output multiset and the error codes for duplicate input
 * (E_DUPLICATE_INPUT), nonzero reserved bits (E_CELL_INVALID) and mixed
 * resolutions (E_RES_MISMATCH) are identical. The input MUST be sorted in
 * ascending H3Index order and contain no H3_NULL entries.
 *
 * @param sorted   Sorted input cells, all at one resolution.
 * @param n        Number of input cells.
 * @param out      Output array, at least n entries (compaction only shrinks).
 * @param outCount Receives the number of compacted cells written.
 * @return E_SUCCESS or the same error code compactCells would return.
 */
H3Error coverageCompactPage(const H3Index *sorted, int64_t n, H3Index *out,
                            int64_t *outCount);

#endif
